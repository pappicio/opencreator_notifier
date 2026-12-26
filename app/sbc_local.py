#!/usr/bin/env python3
"""Plugin installed on the SBC itself: removes what the notifier of the printer had put here over SSH (sbc_apply.sh),
because oc-plugin links the module and its config. Everything changed is copied to config/backup first.

usage: sbc_local.py CONFIG_DIR KLIPPER_DIR
"""
import os
import re
import shutil
import sys
import time
from pathlib import Path

HEADER = re.compile(r"^\[([^\]]+)\]")
NOTE = re.compile(r"^#\s*(?:OpenCreator Notifier - Tunneled integration|Custom macros copied from the Creator 5)\b")
INCLUDE = re.compile(r"^\[include\s+notifier/notifier\.cf\[g\]\]\s*(?:[#;].*)?$")


def strip(text):
    """Drops the [oc_notifier] block with remote_mode, its notes and the include of the custom macros."""
    lines = text.splitlines(True)
    out, k = [], 0
    while k < len(lines):
        body = lines[k].rstrip("\r\n")
        if NOTE.match(body) or INCLUDE.match(body):
            k += 1
            continue
        if re.match(r"^\[oc_notifier\]", body):
            k += 1
            # its options only: a comment or anything not indented and without "key:" belongs to what follows
            while k < len(lines) and re.match(r"^(?:\s*$|[A-Za-z_]+\s*[:=]|[ \t]+\S)", lines[k]):
                k += 1
            continue
        out.append(lines[k])
        k += 1
    return re.sub(r"\n{3,}", "\n\n", "".join(out)).rstrip("\n") + "\n" if out else ""


def main():
    config, klipper = Path(sys.argv[1]), Path(sys.argv[2])
    backup = config / "backup" / ("oc-notifier-" + time.strftime("%Y%m%d-%H%M%S"))

    def save(path):
        backup.mkdir(parents=True, exist_ok=True)
        shutil.copy2(str(path), str(backup / path.name))

    changed = False
    cfg = config / "my-printer.cfg"
    if cfg.is_file():
        old = cfg.read_text(encoding="utf-8", errors="surrogateescape")
        if re.search(r"(?m)^\[oc_notifier\]", old):
            save(cfg)
            tmp = cfg.with_name(cfg.name + ".oc-new")
            tmp.write_text(strip(old), encoding="utf-8", errors="surrogateescape")
            shutil.copymode(str(cfg), str(tmp))
            os.replace(str(tmp), str(cfg))
            changed = True
    for folder in ("plugins", "extras"):
        module = klipper / "klippy" / folder / "oc_notifier.py"
        if module.is_file() and not module.is_symlink():
            save(module)
            module.unlink()
            changed = True
    relay = config / "oc_notifier" / "relay.json"
    if relay.is_file():
        relay.unlink()
        changed = True
        if not any(relay.parent.iterdir()):
            relay.parent.rmdir()
    if changed:
        print("Removed the part that the printer's notifier had installed here (backup: %s)" % backup)


main()
