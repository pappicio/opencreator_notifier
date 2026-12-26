#!/usr/bin/env python3
"""Is the notifier of the other machine installed? One is enough: the installer stops if it is there.
The same file is in opencreator_notifier (printer) and in oc-tunneled-notifier (SBC).

usage: other_notifier.py ID [HOST...]    ID: plugin to look for. HOST: tried first, then what this machine knows.
Prints the address that has it, else exit 1
"""
import ipaddress
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import urllib.request

LISTS = {"opencreator_notifier": ("/api/plugins", "printer"), "oc-tunneled-notifier": ("/api/sbc-plugins", "sbc")}


def address(host):
    """IPv4 of a name. The libc of the printer does not know .local names: Avahi first."""
    try:
        return str(ipaddress.IPv4Address(host))
    except ValueError:
        pass
    for cmd in (["avahi-resolve-host-name", "-4", host], ["/opt/bin/avahi-resolve-host-name", "-4", host],
                ["resolvectl", "query", "-4", "--legend=no", host]):
        if not shutil.which(cmd[0]):
            continue
        try:
            out = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, universal_newlines=True,
                                 timeout=6).stdout
        except (OSError, subprocess.SubprocessError):
            continue
        found = re.search(r"\b\d{1,3}(?:\.\d{1,3}){3}\b", out)
        if found:
            return found.group(0)
    try:
        return socket.gethostbyname(host)
    except OSError:
        return None


def known(plugin):
    """Where the other machine is: its name, then the address saved by API Server / Mode Monitor."""
    if plugin == "oc-tunneled-notifier":
        name, path, key = "opencreatorsbc.local", "/usr/data/opencreator/api-server.json", "remote_host"
    else:
        name, path, key = "opencreatorsoc.local", os.path.expanduser("~/printer_data/config/config.json"), "creator_ip"
    try:
        with open(path, encoding="utf-8") as f:
            saved = str(json.load(f).get(key) or "").strip()
    except (OSError, ValueError, AttributeError):
        saved = ""
    return [name, saved]


def get(url):
    try:
        with urllib.request.urlopen(url, timeout=6) as r:
            return json.load(r)
    except Exception:
        return None


def there(ip, plugin):
    path, side = LISTS[plugin]
    host = get("http://%s:8888/api/host" % ip)                  # running
    if isinstance(host, dict) and host.get("app") == "opencreator_notifier" and host.get("host") == side:
        return True
    data = get("http://%s:8765%s" % (ip, path))                 # installed, also when it is stopped or older
    rows = data.get("plugins") if isinstance(data, dict) else None
    return any(isinstance(p, dict) and p.get("id") == plugin and p.get("installed", True) for p in rows or [])


if __name__ == "__main__":
    seen = {None}
    for name in sys.argv[2:] + known(sys.argv[1]):
        ip = address(name) if name else None
        if ip in seen or ip.startswith("127."):
            continue
        seen.add(ip)
        if there(ip, sys.argv[1]):
            print(ip)
            raise SystemExit(0)
    raise SystemExit(1)
