# OpenCreator Notifier - Klipper macro execution relay to the notifier on the same machine.
import base64
import json
import logging
import os
import queue
import threading
import urllib.request

logger = logging.getLogger(__name__)
DATA = "/usr/data/opencreator/opencreator_notifier_data"


class OCNotifier:
    def __init__(self, config):
        self.printer = config.get_printer()
        self.gcode = self.printer.lookup_object("gcode")
        self.backend_url = config.get("backend_url", "http://127.0.0.1:8888/api/macro-event")
        self._mtime = None
        self._preferences = {}
        self._queue = queue.Queue(maxsize=128)
        self._wrapped = set()
        threading.Thread(target=self._worker_loop, name="oc-notifier-relay", daemon=True).start()
        self.printer.register_event_handler("klippy:ready", self._handle_ready)

    def _get_preferences(self):
        path = os.path.join(DATA, "config.json")
        try:
            mtime = os.stat(path).st_mtime
            if mtime != self._mtime:
                with open(path, "r", encoding="utf-8") as f:
                    prefs = json.load(f).get("macro_preferences", {})
                self._preferences = {str(k).split("@", 1)[0].upper(): v for k, v in prefs.items()} \
                    if isinstance(prefs, dict) else {}
                self._mtime = mtime
        except Exception:
            logger.exception("OpenCreator Notifier could not read macro preferences")
            return {}
        return self._preferences

    def _enqueue_if_enabled(self, name):
        pref = self._get_preferences().get(name)
        if not isinstance(pref, dict) or not pref.get("enabled") or not pref.get("notify"):
            return
        try:
            self._queue.put_nowait(name)
        except queue.Full:
            logger.warning("Macro notification queue is full; skipped %s", name)

    def _worker_loop(self):
        while True:
            name = self._queue.get()
            try:
                with open(os.path.join(DATA, "moonraker.secrets"), "r", encoding="utf-8") as f:
                    token = json.load(f)["opencreator_notifier"]["_relay_token"]
                auth = base64.b64encode((token + ":").encode("utf-8")).decode("ascii")
                request = urllib.request.Request(
                    self.backend_url, data=json.dumps({"name": name}).encode("utf-8"), method="POST",
                    headers={"Content-Type": "application/json", "Authorization": "Basic " + auth})
                with urllib.request.urlopen(request, timeout=5) as response:
                    response.read(1024)
            except Exception as exc:
                logger.warning("Macro notification not sent for %s: %s", name, exc)
            finally:
                self._queue.task_done()

    def _handle_ready(self):
        aliases = {str(macro.alias).upper() for _name, macro in self.printer.lookup_objects("gcode_macro")
                   if getattr(macro, "alias", None)}
        handlers = self.gcode.ready_gcode_handlers
        for alias in aliases:
            original = handlers.get(alias)
            if original is None or alias in self._wrapped or getattr(original, "_oc_notifier_wrapped", False):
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
