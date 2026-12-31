#!/usr/bin/env python3
"""Helper of scripts/apprise_setup.sh, standard library only.

  get CONFIG            "local", the server address, or nothing if it was never chosen
  set CONFIG VALUE      "local" or an address (only when it changes)
  normalize ADDRESS     192.168.1.50 -> http://192.168.1.50:8000, exit 1 if not valid
  host URL / port URL   the parts of it
  ip HOST               IPv4 of a name (.local too), exit 1 if not found
  probe URL             exit 0 if an Apprise server answers there
  payload PLUGIN_DIR    server/ and its sender as tar.gz in base64, to send over SSH
"""
import base64
import io
import json
import os
import re
import socket
import subprocess
import sys
import tarfile
import urllib.request
from urllib.parse import urlsplit

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import oc_net  # noqa: E402

RESOLVERS = (["/opt/bin/avahi-resolve-host-name", "-4"], ["/usr/bin/avahi-resolve-host-name", "-4"])


def load(path):
    try:
        with open(path, encoding="utf-8") as f:
            data = json.load(f)
        return data if isinstance(data, dict) else {}
    except FileNotFoundError:
        return {}


def get(path):
    try:
        data = load(path)
    except (OSError, ValueError):
        return ""
    if "apprise_server" not in data:
        return ""
    return data["apprise_server"] or "local"


def store(path, value):
    value = "" if value == "local" else value
    data = load(path)       # an unreadable file raises: never overwritten
    if data.get("apprise_server") == value:
        return
    data["apprise_server"] = value
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".tmp"
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=2)
    os.replace(tmp, path)


def normalize(text):
    m = re.fullmatch(r"(?:http://)?([A-Za-z0-9][A-Za-z0-9.-]*)(?::([0-9]{1,5}))?((?:/[A-Za-z0-9._-]+)*)/*", text.strip())
    if not m or not 1 <= int(m.group(2) or 8000) <= 65535:
        raise SystemExit(1)
    path = m.group(3)
    if path.endswith("/notify"):
        path = path[:-7]
    return "http://%s:%s%s" % (m.group(1), m.group(2) or "8000", path)


def resolve(host):
    ip = oc_net.known(host)
    if ip:
        return ip
    for cmd in RESOLVERS:
        if host.endswith(".local") and os.access(cmd[0], os.X_OK):
            try:
                out = subprocess.run(cmd + [host], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                     universal_newlines=True, timeout=10).stdout.split()
                if len(out) >= 2:
                    return out[1]
            except (OSError, subprocess.SubprocessError):
                pass
    try:
        return socket.getaddrinfo(host, None, socket.AF_INET, socket.SOCK_STREAM)[0][4][0]
    except OSError:
        raise SystemExit(1)


def probe(url):
    parts = urlsplit(url)
    base = "http://%s:%d%s" % (resolve(parts.hostname), parts.port, parts.path)
    try:
        with urllib.request.urlopen(base + "/status", timeout=6) as r:
            return r.status == 200
    except Exception:
        return False


def payload(root):
    out = io.BytesIO()
    with tarfile.open(fileobj=out, mode="w:gz") as tar:
        for name in ("server/install.sh", "server/oc_apprise_server.py", "app/oc_sender.py"):
            tar.add(os.path.join(root, name), "server/" + os.path.basename(name))
    return base64.b64encode(out.getvalue()).decode("ascii")


def main():
    cmd, args = sys.argv[1], sys.argv[2:]
    if cmd == "get":
        print(get(args[0]))
    elif cmd == "set":
        store(args[0], args[1])
    elif cmd == "normalize":
        print(normalize(args[0]))
    elif cmd == "host":
        print(urlsplit(args[0]).hostname)
    elif cmd == "port":
        print(urlsplit(args[0]).port)
    elif cmd == "ip":
        print(resolve(args[0]))
    elif cmd == "probe":
        raise SystemExit(0 if probe(args[0]) else 1)
    elif cmd == "payload":
        print(payload(args[0]))
    else:
        raise SystemExit(2)


if __name__ == "__main__":
    main()
