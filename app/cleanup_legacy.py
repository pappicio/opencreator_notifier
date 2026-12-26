#!/usr/bin/env python3
"""Remove links, includes and sections left by pre oc-plugin-manager versions.

Everything the plugin needs is now declared in opencreator-plugin.json.
Every file is copied to the backup folder before it is changed or removed.
Custom macros (notifier/notifier.cfg) and plugin data are never touched.
"""
import os
import re
import shutil
import time
from pathlib import Path

CONFIG = Path(os.environ.get("OC_CONFIG_DIR") or "/usr/data/opencreator/klipper/config")
KLIPPER = Path(os.environ.get("OC_KLIPPER_DIR") or "/usr/data/opencreator/klipper/klipper")
DATA = Path(os.environ.get("OC_NOTIFIER_DATA") or "/usr/data/opencreator/opencreator_notifier_data")
PLUGIN = Path(os.environ.get("OC_PLUGIN_DIR") or Path(__file__).resolve().parent.parent)
BACKUP = DATA / "backup" / time.strftime("%Y%m%d-%H%M%S")

GENERATED = str(DATA / "moonraker-generated.conf")
MOONRAKER_INCLUDES = {"notifier/moonraker.conf", GENERATED}
KLIPPER_INCLUDES = {"notifier/notifier.cfg", "oc_notifier.cfg"}
MOONRAKER_SECTIONS = {"notifier oc_relay"}
INCLUDE_RE = re.compile(r"^\[include\s+(.+)\]\s*(?:[#;].*)?$")


def log(message):
    print("[cleanup] " + message)


def backup(path):
    target = BACKUP / str(path).lstrip("/")
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(str(path), str(target), follow_symlinks=False)


def remove(path):
    backup(path)
    path.unlink()
    log("removed " + str(path))


def strip(path, includes, sections=()):
    """Drop the given include lines and sections from one config file."""
    if path.is_symlink() or not path.is_file():
        return
    text = path.read_bytes().decode("utf-8", errors="surrogateescape")
    kept, skipping = [], False
    for line in text.splitlines(True):
        body = line.rstrip("\r\n")
        if skipping:
            # a section ends at the next header or unindented comment
            if not body.startswith(("[", "#", ";")):
                continue
            skipping = False
        match = INCLUDE_RE.match(body)
        if match and match.group(1).strip() in includes:
            continue
        if body.startswith("[") and body[1:body.find("]")].strip() in sections:
            skipping = True
            continue
        kept.append(line)
    new = "".join(kept)
    if new == text:
        return
    backup(path)
    tmp = path.with_name(path.name + ".oc-tmp")
    tmp.write_bytes(new.encode("utf-8", errors="surrogateescape"))
    shutil.copymode(str(path), str(tmp))
    os.replace(str(tmp), str(path))
    log("cleaned " + str(path))


def inside_plugins(path):
    """True for the links oc-plugin itself makes."""
    if not path.is_symlink():
        return False
    return os.path.realpath(str(path)).startswith(os.path.realpath(str(PLUGIN.parent)) + os.sep)


def main():
    strip(CONFIG / "moonraker.conf", MOONRAKER_INCLUDES, MOONRAKER_SECTIONS)

    old = CONFIG / "notifier" / "moonraker.conf"
    if old.is_file() and not old.is_symlink():
        lines = [l.strip() for l in old.read_text(errors="replace").splitlines()]
        lines = [l for l in lines if l and not l.startswith("#")]
        if lines == ["[include %s]" % GENERATED]:
            remove(old)
        else:
            log("left untouched (edited by hand): " + str(old))

    # Moonraker secrets link: only the removed [notifier] relay used it.
    link = CONFIG.parent / "moonraker.secrets"
    ours = {str(DATA / "moonraker.secrets"), str(PLUGIN / "data" / "moonraker.secrets")}
    if link.is_symlink() and os.readlink(str(link)) in ours:
        remove(link)

    printer_cfgs = [
        CONFIG / "printer.cfg",
        CONFIG / "my-printer.cfg",
        *sorted(CONFIG.glob("printer.*.cfg")),
    ]
    for path in dict.fromkeys(printer_cfgs):
        strip(path, KLIPPER_INCLUDES)

    stale = CONFIG / "oc_notifier.cfg"
    if stale.is_file() and not stale.is_symlink():
        content = stale.read_text(errors="replace")
        if "[oc_notifier]" in content and "remote_mode" not in content:
            remove(stale)

    link = CONFIG / "plugins" / "opencreator_notifier.cfg"
    if link.is_file() and not link.is_symlink():
        remove(link)

    # A hand-made copy of the module would make oc-plugin refuse the install.
    for folder in ("extras", "plugins"):
        module = KLIPPER / "klippy" / folder / "oc_notifier.py"
        if not (module.exists() or module.is_symlink()) or inside_plugins(module):
            continue
        broken = module.is_symlink() and not module.exists()
        if broken or "OpenCreator Notifier" in module.read_text(errors="replace"):
            remove(module)

    if BACKUP.is_dir():
        log("backup: " + str(BACKUP))
    else:
        log("nothing to clean")


if __name__ == "__main__":
    main()
