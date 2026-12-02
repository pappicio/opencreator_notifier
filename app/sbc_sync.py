#!/usr/bin/env python3
"""Copy the custom macro file to the SBC through its Moonraker API (SoC mode)."""
import ipaddress
import json
import logging
import urllib.error
import urllib.request
import uuid
from pathlib import Path

logger = logging.getLogger("telegram_notify")

API_CONFIG = "/usr/data/opencreator/api-server.json"
INCLUDE = "[include notifier/notifier.cf[g]]"
TIMEOUT = 4


def sbc_url():
    try:
        with open(API_CONFIG, encoding="utf-8") as f:
            host = str(json.load(f).get("remote_host", "")).strip()
        address = ipaddress.ip_address(host)
    except (OSError, ValueError, AttributeError):
        return None
    if address.is_loopback:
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
