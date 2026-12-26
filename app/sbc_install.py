#!/usr/bin/env python3
"""Helper for scripts/install_sbc.sh (runs on the Creator 5).

  detect   print the SBC address if a Moonraker answers there, else exit 1
  payload  print the script to run on the SBC (module + relay token inline)
  done     IP: remember that this payload was installed on that SBC
  own      IP: exit 0 if that SBC runs its own notifier
  current  IP: exit 0 if that SBC still has it, so that no SSH is needed
"""
import base64
import hashlib
import json
import re
import os
import secrets
import sys
import urllib.request
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from moonraker_config import build_secrets  # noqa: E402
from sbc_sync import resolve_host  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
API_CONFIG = "/usr/data/opencreator/api-server.json"
SECRETS = Path("/usr/data/opencreator/opencreator_notifier_data/moonraker.secrets")
DEFAULT_HOST = "opencreatorsbc.local"
DONE = SECRETS.parent / "sbc_done"
APPLY = 1       # raise it when sbc_apply.sh leaves something different on the SBC: the next update asks for SSH again
MODULE_085 = "a496d8d02a8b0c5d62d05f42b97a6f718d33a058fdf443f2da5f058bcbaffa8a"     # 0.8.5, the only one with another DONE format


def sbc_host():
    try:
        with open(API_CONFIG, encoding="utf-8") as f:
            host = str(json.load(f).get("remote_host", "")).strip()
    except (OSError, ValueError, AttributeError):
        host = ""
    return host or DEFAULT_HOST


def detect():
    address = resolve_host(sbc_host())
    if address is None or address.is_loopback:
        return None
    host = "[%s]" % address.compressed if address.version == 6 else address.compressed
    try:
        with urllib.request.urlopen("http://%s:7125/server/info" % host, timeout=4) as r:
            if r.status != 200:
                return None
    except Exception:
        return None
    return address.compressed


def relay_token():
    try:
        token = json.loads(SECRETS.read_text(encoding="utf-8"))["opencreator_notifier"]["_relay_token"]
        if isinstance(token, str) and len(token) >= 32:
            return token
    except (OSError, ValueError, KeyError, TypeError):
        pass
    # First install: the service has not created the secrets yet. The app keeps
    # an existing token, so creating the file here is safe.
    SECRETS.parent.mkdir(parents=True, exist_ok=True)
    data = build_secrets({}, secrets.token_hex(32))
    tmp = SECRETS.with_suffix(".secrets.tmp")
    tmp.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    tmp.chmod(0o600)
    tmp.replace(SECRETS)
    return data["opencreator_notifier"]["_relay_token"]


def payload_text():
    module = base64.b64encode((ROOT / "klippy" / "oc_notifier.py").read_bytes()).decode("ascii")
    apply_script = (ROOT / "app" / "sbc_apply.sh").read_text(encoding="utf-8")
    return ("OC_MODULE_B64='%s'\nOC_TOKEN='%s'\nexport OC_MODULE_B64 OC_TOKEN\n%s"
            % (module, relay_token(), apply_script))


def module_sha():
    return hashlib.sha256((ROOT / "klippy" / "oc_notifier.py").read_bytes()).hexdigest()


def fingerprint(ip):
    return "%d %s %s" % (APPLY, ip, module_sha())


def is_done(ip):
    text = DONE.read_text(encoding="utf-8").strip()
    return text == fingerprint(ip) or (re.fullmatch("[0-9a-f]{64}", text) is not None and APPLY == 1
                                       and module_sha() == MODULE_085)


def own(ip):
    try:
        with urllib.request.urlopen("http://%s:8888/api/host" % ("[%s]" % ip if ":" in ip else ip), timeout=4) as r:
            data = json.load(r)
        return data["app"] == "opencreator_notifier" and data["host"] == "sbc"
    except Exception:
        return False


def current(ip):
    """Same module and token as the last time, and the SBC's config still has them (read from its Moonraker)."""
    try:
        if not is_done(ip):
            return False
        base = "http://%s:7125/server/files/config/" % ("[%s]" % ip if ":" in ip else ip)
        with urllib.request.urlopen(base + "oc_notifier/relay.json", timeout=5) as r:
            if json.load(r)["opencreator_notifier"]["_relay_token"] != relay_token():
                return False
        with urllib.request.urlopen(base + "my-printer.cfg", timeout=5) as r:
            return re.search(r"(?m)^\[oc_notifier\]", r.read().decode("utf-8", "replace")) is not None
    except Exception:
        return False


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "detect":
        ip = detect()
        if not ip:
            raise SystemExit(1)
        print(ip)
    elif cmd == "payload":
        sys.stdout.write(payload_text())
    elif cmd == "done" and len(sys.argv) > 2:
        DONE.write_text(fingerprint(sys.argv[2]) + "\n", encoding="utf-8")
    elif cmd == "own" and len(sys.argv) > 2:
        raise SystemExit(0 if own(sys.argv[2]) else 1)
    elif cmd == "current" and len(sys.argv) > 2:
        raise SystemExit(0 if current(sys.argv[2]) else 1)
    else:
        raise SystemExit("usage: sbc_install.py detect|payload|done IP|own IP|current IP")
