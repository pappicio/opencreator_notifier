#!/usr/bin/env python3
"""Copy the custom macro file to the SBC through its Moonraker API (SoC mode)."""
import ipaddress
import json
import logging
import socket
import subprocess
import urllib.error
import urllib.request
import uuid
from pathlib import Path

import oc_net

logger = logging.getLogger("telegram_notify")

API_CONFIG = "/usr/data/opencreator/api-server.json"
INCLUDE = "[include notifier/notifier.cf[g]]"
TIMEOUT = 4
AVAHI_RESOLVER = "/opt/bin/avahi-resolve-host-name"


def resolve_host(host):
    """IP address object for a name or address, or None.

    The Creator libc cannot resolve .local names: ask Avahi first.
    """
    host = str(host or "").strip()
    if not host:
        return None
    try:
        return ipaddress.ip_address(host)
    except ValueError:
        pass
    known = oc_net.known(host)
    if known:
        return ipaddress.ip_address(known)
    try:
        result = subprocess.run(
            [AVAHI_RESOLVER, "-4", host], stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL, universal_newlines=True, timeout=10)
        parts = result.stdout.split()
        if result.returncode == 0 and len(parts) >= 2:
            return ipaddress.ip_address(parts[1])
    except (OSError, ValueError, subprocess.SubprocessError):
        pass
    try:
        return ipaddress.ip_address(socket.gethostbyname(host))
    except (OSError, ValueError):
        return None


def sbc_url():
    try:
        with open(API_CONFIG, encoding="utf-8") as f:
            address = resolve_host(oc_net.linked() or json.load(f).get("remote_host"))
    except (OSError, ValueError, AttributeError):
        return None
    if address is None or address.is_loopback:
        return None
    host = "[%s]" % address.compressed if address.version == 6 else address.compressed
    return "http://%s:7125" % host


def _upload(base, folder, name, data):
    boundary = uuid.uuid4().hex
    body = b""
    for key, value in (("root", "config"), ("path", folder)):
        body += ('--%s\r\nContent-Disposition: form-data; name="%s"\r\n\r\n%s\r\n'
                 % (boundary, key, value)).encode()
    body += ('--%s\r\nContent-Disposition: form-data; name="file"; filename="%s"\r\n'
             'Content-Type: application/octet-stream\r\n\r\n' % (boundary, name)).encode()
    body += data + ("\r\n--%s--\r\n" % boundary).encode()
    request = urllib.request.Request(
        base + "/server/files/upload", data=body, method="POST",
        headers={"Content-Type": "multipart/form-data; boundary=" + boundary})
    with urllib.request.urlopen(request, timeout=TIMEOUT) as response:
        response.read()


def push_custom_macros(config_dir):
    """Return {"status": synced|no_file|not_configured|no_integration|failed}."""
    source = Path(config_dir) / "notifier" / "notifier.cfg"
    if not source.is_file():
        return {"status": "no_file"}
    base = sbc_url()
    if not base:
        return {"status": "not_configured"}
    try:
        data = source.read_bytes()
        try:
            with urllib.request.urlopen(base + "/server/files/config/notifier/notifier.cfg",
                                        timeout=TIMEOUT) as response:
                current = response.read(len(data) + 1)
        except urllib.error.HTTPError as exc:
            if exc.code != 404:
                raise
            current = None
        changed = current != data
        if changed:
            _upload(base, "notifier", "notifier.cfg", data)
        # The SBC integration file must include the copy; add the line if missing.
        try:
            with urllib.request.urlopen(base + "/server/files/config/oc_notifier.cfg",
                                        timeout=TIMEOUT) as response:
                integration = response.read(65536).decode("utf-8")
        except urllib.error.HTTPError as exc:
            if exc.code == 404:
                return {"status": "no_integration"}
            raise
        if INCLUDE not in integration:
            integration = integration.rstrip("\n") + "\n\n" + INCLUDE + "\n"
            _upload(base, "", "oc_notifier.cfg", integration.encode("utf-8"))
    except Exception as exc:
        logger.warning("Custom macro copy to SBC failed: %s", exc)
        return {"status": "failed", "message": str(exc)[:200]}
    if changed:
        logger.info("Custom macros copied to SBC: %s", base)
    return {"status": "synced", "changed": changed}
