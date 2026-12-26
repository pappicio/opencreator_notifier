# OpenCreator Notifier - Klipper macro execution relay.
import base64
import http.server
import json
import logging
import os
import queue
import socket
import threading
import urllib.error
import urllib.request
from urllib.parse import urlparse, urlunparse

logger = logging.getLogger(__name__)

DEFAULT_CREATOR_HOST = "opencreatorsoc.local"
DEFAULT_RELAY_TOKEN_FILE = "/home/pi/printer_data/config/oc_notifier/relay.json"


PLUGIN_PATH = "/api/plugin-event"
PLUGIN_BODY_MAX = 3 * 1024 * 1024


class PluginRelay(http.server.BaseHTTPRequestHandler):
    """On the SBC: plugins call 127.0.0.1:8888 as on the Creator, this forwards to it."""
    timeout = 10
    notifier = None

    def _reply(self, status, body):
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        try:
            size = int(self.headers.get("Content-Length") or 0)
        except ValueError:
            size = 0
        if self.path != PLUGIN_PATH or self.headers.get("Origin"):
            return self._reply(404, b'{"error": "Not found"}')
        if not 0 < size <= PLUGIN_BODY_MAX:
            return self._reply(400, b'{"error": "Invalid plugin event size"}')
        data = self.rfile.read(size)
        notifier = PluginRelay.notifier
        if not notifier.creator_ready():
            return self._reply(503, b'{"error": "Creator not found on the network"}')
        target = urlunparse(urlparse(notifier.backend_url)._replace(path=PLUGIN_PATH, query="", fragment=""))
        request = urllib.request.Request(
            target, data=data, method="POST", headers={"Content-Type": "application/json"})
        try:
            with urllib.request.urlopen(request, timeout=8) as response:
                status, body = response.status, response.read(65536)
        except urllib.error.HTTPError as exc:
            status, body = exc.code, exc.read(65536)
        except Exception as exc:
            logger.warning("Creator notifier not reachable: %s", exc)
            notifier.creator_found = False
            status, body = 503, b'{"error": "Creator notifier not reachable"}'
        self._reply(status, body)

    def log_message(self, *args):
        pass


class PluginRelayServer(http.server.ThreadingHTTPServer):
    daemon_threads = True


# One per process: Klipper RESTART builds the objects again in the same process.
_relay_server = None


def start_plugin_relay(notifier, port):
    global _relay_server
    PluginRelay.notifier = notifier
    if _relay_server is not None:
        return
    try:
        _relay_server = PluginRelayServer(("127.0.0.1", port), PluginRelay)
    except OSError as exc:
        logger.warning("Plugin relay not started on port %d: %s", port, exc)
        return
    threading.Thread(target=_relay_server.serve_forever, name="oc-plugin-relay", daemon=True).start()


class OCNotifier:
    def __init__(self, config):
        self.printer = config.get_printer()
        self.gcode = self.printer.lookup_object("gcode")
        self.data_dir = "/usr/data/opencreator/opencreator_notifier_data"
        if not os.path.isdir("/usr/data/opencreator"):      # the plugin itself is installed on the SBC
            self.data_dir = os.path.expanduser("~/printer_data/opencreator_notifier_data")
        self.preferences_file = os.path.join(self.data_dir, "config.json")
        self.secrets_file = os.path.join(self.data_dir, "moonraker.secrets")
        self.remote_mode = config.getboolean("remote_mode", False)
        self.backend_url = config.get(
            "backend_url", "http://127.0.0.1:8888/api/macro-event"
        )
        self.relay_token_file = config.get(
            "relay_token_file",
            DEFAULT_RELAY_TOKEN_FILE if self.remote_mode else self.secrets_file,
        )
        self.creator_host = config.get("creator_host", DEFAULT_CREATOR_HOST)
        self._cache_mtime = None
        self._preferences = {}
        self._queue = queue.Queue(maxsize=128)
        self._wrapped = set()

        self.creator_found = False
        if self.remote_mode:
            self._apply_tunneled_host_ip()
            start_plugin_relay(self, config.getint("relay_port", 8888))

        self._worker = threading.Thread(
            target=self._worker_loop, name="oc-notifier-relay", daemon=True
        )
        self._worker.start()
        self.printer.register_event_handler("klippy:ready", self._handle_ready)

    def _resolve_ipv4(self, host):
        if not host:
            return ""
        try:
            infos = socket.getaddrinfo(
                host, None, socket.AF_INET, socket.SOCK_STREAM
            )
            if infos:
                return infos[0][4][0]
        except Exception:
            logger.debug("Could not resolve IPv4 for %s", host, exc_info=True)
        return ""

    def _replace_url_host(self, url, new_ip):
        parsed = urlparse(url)
        if not parsed.scheme or not new_ip:
            return url
        port = parsed.port
        netloc = f"{new_ip}:{port}" if port is not None else new_ip
        return urlunparse(
            (
                parsed.scheme,
                netloc,
                parsed.path,
                parsed.params,
                parsed.query,
                parsed.fragment,
            )
        )

    def _apply_tunneled_host_ip(self):
        resolved_ip = self._resolve_ipv4(self.creator_host)
        if not resolved_ip:
            return
        self.creator_found = True
        new_url = self._replace_url_host(self.backend_url, resolved_ip)
        if new_url and new_url != self.backend_url:
            logger.info(
                "Tunneled mode: using backend_url=%s (resolved %s -> %s)",
                new_url,
                self.creator_host,
                resolved_ip,
            )
            self.backend_url = new_url

    def creator_ready(self):
        """Looks the Creator up again if it was off, or stopped answering."""
        if not self.creator_found:
            self._apply_tunneled_host_ip()
        return self.creator_found

    def _get_preferences(self):
        try:
            mtime = os.stat(self.preferences_file).st_mtime
            if mtime != self._cache_mtime:
                with open(self.preferences_file, "r", encoding="utf-8") as file:
                    data = json.load(file)
                prefs = data.get("macro_preferences", {})
                self._preferences = prefs if isinstance(prefs, dict) else {}
                self._cache_mtime = mtime
        except Exception:
            logger.exception("OpenCreator Notifier could not read macro preferences")
            return {}
        return self._preferences

    def _enqueue_if_enabled(self, name):
        key = str(name).upper()
        if self.remote_mode:
            try:
                self._queue.put_nowait(key)
            except queue.Full:
                logger.warning("Macro notification queue is full; skipped %s", key)
            return

        prefs = self._get_preferences()
        pref = prefs.get(key)
        if pref is None:
            # Backward compatibility while an older backend is still running.
            pref = next(
                (value for old_key, value in prefs.items()
                 if str(old_key).split("@", 1)[0].upper() == key),
                {}
            )
        if not isinstance(pref, dict):
            return
        if not pref.get("enabled") or not pref.get("notify"):
            return
        try:
            self._queue.put_nowait(key)
        except queue.Full:
            logger.warning("Macro notification queue is full; skipped %s", key)

    def _relay_token(self):
        with open(self.relay_token_file, "r", encoding="utf-8") as file:
            data = json.load(file)
        token = data.get("opencreator_notifier", {}).get("_relay_token", "")
        if not isinstance(token, str) or not token:
            raise ValueError("Relay token is missing")
        return token

    def _worker_loop(self):
        while True:
            name = self._queue.get()
            try:
                if self.remote_mode and not self.creator_ready():
                    raise ConnectionError("Creator not found on the network")
                token = self._relay_token()
                auth = base64.b64encode((token + ":").encode("utf-8")).decode("ascii")
                body = json.dumps({"name": name}).encode("utf-8")
                request = urllib.request.Request(
                    self.backend_url,
                    data=body,
                    headers={
                        "Content-Type": "application/json",
                        "Authorization": "Basic " + auth
                    },
                    method="POST"
                )
                with urllib.request.urlopen(request, timeout=5) as response:
                    response.read(1024)
            except Exception:
                self.creator_found = False
                logger.exception("Macro notification relay failed for %s", name)
            finally:
                self._queue.task_done()

    def _handle_ready(self):
        aliases = set()
        for _object_name, macro in self.printer.lookup_objects("gcode_macro"):
            alias = getattr(macro, "alias", None)
            if alias:
                aliases.add(str(alias).upper())

        handlers = self.gcode.ready_gcode_handlers
        for alias in aliases:
            original = handlers.get(alias)
            if original is None or alias in self._wrapped:
                continue
            if getattr(original, "_oc_notifier_wrapped", False):
                self._wrapped.add(alias)
                continue

            def wrapped(*args, _original=original, _alias=alias, **kwargs):
                result = _original(*args, **kwargs)
                self._enqueue_if_enabled(_alias)
                return result

            wrapped._oc_notifier_wrapped = True
            handlers[alias] = wrapped
            self._wrapped.add(alias)

        logger.info("OpenCreator Notifier monitoring %d macro command(s)", len(self._wrapped))


def load_config(config):
    return OCNotifier(config)