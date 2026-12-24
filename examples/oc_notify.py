import json
import urllib.request


def oc_notify(source, message, photo=False, macro=""):
    """Same call on the Creator and on the SBC. True if queued. Never raises."""
    body = json.dumps({"source": source, "message": message, "photo": bool(photo), "macro": macro}).encode("utf-8")
    try:
        req = urllib.request.Request("http://127.0.0.1:8888/api/plugin-event", data=body,
                                     headers={"Content-Type": "application/json"})
        with urllib.request.urlopen(req, timeout=12) as r:
            return bool(json.load(r).get("accepted"))
    except Exception:
        return False
