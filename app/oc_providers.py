#!/usr/bin/env python3
"""One-shot provider helper for the native notifier core.

Provider definitions and validation live in app/providers/*/provider.py.
The C core runs this helper only when it needs them and it exits at once.

  definitions                    -> JSON list (same as get_provider_definitions())
  validate-batch  (stdin: [{"provider": id, "settings": {...}}, ...])
                                 -> JSON list of {"settings","url"} or {"error"}
"""
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from provider_manager import get_provider_definitions, validate_service  # noqa: E402


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "definitions":
        json.dump(get_provider_definitions(), sys.stdout)
        return 0
    if cmd == "validate-batch":
        jobs = json.load(sys.stdin)
        results = []
        for job in jobs:
            try:
                settings, url = validate_service(str(job.get("provider", "")), job.get("settings", {}))
                results.append({"settings": settings, "url": url})
            except Exception as exc:  # ValueError and anything a provider raises
                results.append({"error": str(exc)})
        json.dump(results, sys.stdout)
        return 0
    sys.stderr.write("usage: oc_providers.py definitions|validate-batch\n")
    return 2


if __name__ == "__main__":
    sys.exit(main())
