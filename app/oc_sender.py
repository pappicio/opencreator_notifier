#!/usr/bin/env python3
"""One-shot Apprise sender.

Started by the notifier only when a notification has to be delivered:
reads a JSON job on stdin, sends it, prints a JSON list of results on stdout
and exits, so Apprise (and its imports) never stay resident in RAM.

stdin : {"services": [...], "title": str, "message": str, "attachment": str|null}
stdout: [{"id","name","success","message"}, ...]
"""
import json
import logging
import sys

import apprise

logger = logging.getLogger("opencreator.notifier")


def send_to_service(service, title, message, attachment=None):
    if not service.get("enabled", True):
        return False, "Service disabled"

    url = str(service.get("url", "")).strip()
    if not url:
        return False, "Service URL not configured"

    notifier = apprise.Apprise()

    if not notifier.add(url):
        return False, "Invalid service configuration"

    try:
        result = notifier.notify(title=title, body=message, attach=attachment)
        if result:
            return True, "Notification sent"
        return False, "Notification delivery failed"
    except Exception as exc:
        logger.exception("Apprise delivery failed")
        return False, str(exc)


def send_to_all(services, title, message, attachment=None):
    results = []

    for service in services:
        if not service.get("enabled", True):
            continue

        success, detail = send_to_service(service, title, message, attachment)

        results.append({
            "id": service.get("id", ""),
            "name": service.get("name", "Unnamed"),
            "success": success,
            "message": detail
        })

    return results


def main():
    job = json.load(sys.stdin)
    results = send_to_all(
        job.get("services", []),
        job.get("title", ""),
        job.get("message", ""),
        job.get("attachment")
    )
    sys.stdout.write(json.dumps(results))
    sys.stdout.flush()
    return 0


if __name__ == "__main__":
    sys.exit(main())
