#!/usr/bin/env python3
"""Small Apprise server for OpenCreator Notifier: POST /notify/ (urls, title, body, attach) and GET /status, like the
official caronc/apprise server, which can be used instead. Only addresses of the local network can use it.

Apprise is started for every notification and exits (oc_sender.py): nothing heavy stays in memory.
"""
import email.parser
import email.policy
import http.server
import ipaddress
import json
import os
import subprocess
import sys
import tempfile
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
PORT = int(os.environ.get("OC_PORT") or 8000)
MAX_BODY = 6 * 1024 * 1024
one_at_a_time = threading.Lock()
waiting = threading.BoundedSemaphore(8)


def parse_form(ctype, data):
    message = email.parser.BytesParser(policy=email.policy.HTTP).parsebytes(
        b"Content-Type: " + ctype.encode("latin-1") + b"\r\n\r\n" + data)
    if not message.is_multipart():
        raise ValueError("multipart/form-data expected")
    fields, image = {}, None
    for part in message.iter_parts():
        name = part.get_param("name", header="content-disposition")
        content = part.get_payload(decode=True) or b""
        if part.get_filename():
            image = image or content
        elif name:
            fields[name] = content.decode("utf-8", "replace")
    return fields, image


def deliver(fields, image):
    """(ok, error)"""
    path = None
    try:
        if image:
            fd, path = tempfile.mkstemp(prefix="oc-apprise-", suffix=".png" if image[:4] == b"\x89PNG" else ".jpg")
            with os.fdopen(fd, "wb") as f:
                f.write(image)
        job = {"services": [{"id": "1", "url": fields["urls"]}], "title": fields.get("title", ""),
               "message": fields["body"], "attachment": path}
        with one_at_a_time:
            r = subprocess.run([sys.executable, os.path.join(HERE, "oc_sender.py")], input=json.dumps(job),
                               stdout=subprocess.PIPE, universal_newlines=True, timeout=90)
        result = json.loads(r.stdout)[0]
        return bool(result["success"]), result["message"]
    except (OSError, ValueError, IndexError, KeyError, subprocess.SubprocessError) as exc:
        return False, "Apprise failed: %s" % type(exc).__name__
    finally:
        if path:
            os.unlink(path)


class Handler(http.server.BaseHTTPRequestHandler):
    timeout = 30
    server_version = "oc-apprise-server"

    def reply(self, code, **data):
        body = json.dumps(data).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def allowed(self):
        ip = ipaddress.ip_address(self.client_address[0])
        if (ip.is_private or ip.is_loopback) and not self.headers.get("Origin"):     # no web pages of other sites
            return True
        self.reply(403, error="Only from the local network")
        return False

    def do_GET(self):
        if self.allowed():
            if self.path.rstrip("/") == "/status":
                self.reply(200, status="OK")
            else:
                self.reply(404, error="Not found")

    def do_POST(self):
        if not self.allowed():
            return
        if self.path.rstrip("/") != "/notify":
            return self.reply(404, error="Not found")
        try:
            size = int(self.headers.get("Content-Length") or 0)
        except ValueError:
            size = 0
        if not 0 < size <= MAX_BODY:
            return self.reply(413 if size > MAX_BODY else 400, error="Invalid size")
        data = self.rfile.read(size)
        try:
            fields, image = parse_form(self.headers.get("Content-Type", ""), data)
        except Exception:
            return self.reply(400, error="Invalid form")
        if not fields.get("urls") or not fields.get("body"):
            return self.reply(400, error="urls and body are required")
        if not waiting.acquire(blocking=False):
            return self.reply(429, error="Too many notifications waiting")
        try:
            ok, error = deliver(fields, image)
        finally:
            waiting.release()
        if ok:
            self.reply(200, error=None)
        else:
            self.reply(424, error=error)

    def log_message(self, fmt, *args):       # never the service addresses: they hold tokens
        sys.stderr.write("%s %s\n" % (self.client_address[0], fmt % args))


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True


if __name__ == "__main__":
    print("Apprise server for OpenCreator Notifier on port %d" % PORT, flush=True)
    Server(("0.0.0.0", PORT), Handler).serve_forever()
