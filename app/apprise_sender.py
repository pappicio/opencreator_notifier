"""Notification delivery without keeping Apprise in memory.

The notifier process never imports Apprise: every delivery runs
oc_sender.py in a short-lived child process (same interpreter, i.e. the
plugin virtual environment) that exits when it is done.
"""
import json
import logging
import os
import subprocess
import sys

logger = logging.getLogger("opencreator.notifier")

HELPER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "oc_sender.py")
SEND_TIMEOUT = 180


def send_to_all(services, title, message, attachment=None):
    enabled = [s for s in services if s.get("enabled", True)]
    if not enabled:
        return []

    def failure(detail):
        return [{
            "id": s.get("id", ""),
            "name": s.get("name", "Unnamed"),
            "success": False,
            "message": detail
        } for s in enabled]

    job = {
        "services": enabled,
        "title": title,
        "message": message,
        "attachment": attachment
    }

    try:
        proc = subprocess.run(
            [sys.executable, HELPER],
            input=json.dumps(job).encode("utf-8"),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=SEND_TIMEOUT,
            check=False
        )
    except subprocess.TimeoutExpired:
        logger.warning("Notification helper timed out")
        return failure("Notification helper timed out")
    except OSError as exc:
        logger.warning("Notification helper could not start: %s", exc)
        return failure("Notification helper could not start")

    if proc.returncode != 0:
        tail = proc.stderr.decode("utf-8", "replace").strip().splitlines()[-1:]
        logger.warning("Notification helper failed (exit %s): %s",
                       proc.returncode, " ".join(tail))
        return failure("Notification helper failed")

    try:
        results = json.loads(proc.stdout.decode("utf-8"))
        if not isinstance(results, list):
            raise ValueError("unexpected output")
        return results
    except ValueError as exc:
        logger.warning("Notification helper returned invalid data: %s", exc)
        return failure("Notification helper returned invalid data")
