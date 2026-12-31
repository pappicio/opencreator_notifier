#!/usr/bin/env python3
"""Helper for scripts/install_sbc.sh (runs on the Creator 5).

  detect      print the SBC address if a Moonraker answers there, else exit 1
  own     IP: exit 0 if that SBC runs its own notifier
  module  IP: exit 0 if that SBC can report its macros: Mode Monitor 2.10.0 or later, or the module that older versions
              of this plugin put there over SSH
"""
import json
import os
import re
import sys
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import oc_net  # noqa: E402
from sbc_sync import resolve_host  # noqa: E402

API_CONFIG = "/usr/data/opencreator/api-server.json"
DEFAULT_HOST = "opencreatorsbc.local"
MODE_MONITOR = (2, 10, 0)


def sbc_host():
    try:
        with open(API_CONFIG, encoding="utf-8") as f:
            host = str(json.load(f).get("remote_host", "")).strip()
    except (OSError, ValueError, AttributeError):
        host = ""
    return oc_net.linked() or host or DEFAULT_HOST


def get(ip, port, path):
    try:
        with urllib.request.urlopen("http://%s:%d%s" % ("[%s]" % ip if ":" in ip else ip, port, path), timeout=8) as r:
            return r.read().decode("utf-8", "replace")
    except Exception:
        return ""


def detect():
    address = resolve_host(sbc_host())
    if address is None or address.is_loopback or not get(address.compressed, 7125, "/server/info"):
        return None
    return address.compressed


def own(ip):
    try:
        data = json.loads(get(ip, 8888, "/api/host"))
        return data["app"] == "opencreator_notifier" and data["host"] == "sbc"
    except (ValueError, KeyError, TypeError):
        return False


def module(ip):
    try:
        for plugin in json.loads(get(ip, 8765, "/api/sbc-plugins"))["plugins"]:
            if plugin.get("id") == "oc-tunneled-mode-monitor":
                if tuple(int(n) for n in re.findall(r"\d+", str(plugin.get("version")))[:3]) >= MODE_MONITOR:
                    return True
    except (ValueError, KeyError, TypeError, AttributeError):
        pass
    return re.search(r"(?m)^\[oc_notifier\]", get(ip, 7125, "/server/files/config/my-printer.cfg")) is not None


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "detect":
        ip = detect()
        if not ip:
            raise SystemExit(1)
        print(ip)
    elif cmd in ("own", "module") and len(sys.argv) > 2:
        raise SystemExit(0 if {"own": own, "module": module}[cmd](sys.argv[2]) else 1)
    else:
        raise SystemExit("usage: sbc_install.py detect|own IP|module IP")
