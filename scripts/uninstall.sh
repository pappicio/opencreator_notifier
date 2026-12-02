#!/bin/sh
set -eu

PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
VENV="/usr/data/opencreator/sunrise-venv"

# Remove only the symlink owned by this plugin. Preserve the secrets file.
MOONRAKER_DATA_DIR="${OC_MOONRAKER_DATA_DIR:-/usr/data/opencreator/klipper}"
DATA_DIR="/usr/data/opencreator/opencreator_notifier_data"
SECRET_FILE="$DATA_DIR/moonraker.secrets"
LEGACY_SECRET_FILE="$PLUGIN_DIR/data/moonraker.secrets"
SECRET_LINK="$MOONRAKER_DATA_DIR/moonraker.secrets"

if [ -L "$SECRET_LINK" ]; then
    CURRENT_TARGET="$(readlink "$SECRET_LINK")"
    if [ "$CURRENT_TARGET" = "$SECRET_FILE" ] ||
       [ "$CURRENT_TARGET" = "$LEGACY_SECRET_FILE" ]; then
        rm "$SECRET_LINK"
        echo "[OpenCreator Notifier] Moonraker secrets link removed."
    else
        echo "[OpenCreator Notifier] Unrelated Moonraker secrets link left untouched."
    fi
elif [ -e "$SECRET_LINK" ]; then
    echo "[OpenCreator Notifier] Moonraker secrets file left untouched."
fi

# Remove only the legacy include previously created by this plugin.
/usr/data/python-hf/bin/python3 - "$MOONRAKER_DATA_DIR/config/notifier/moonraker.conf" <<'PYREMOVE'
from pathlib import Path
import sys

path = Path(sys.argv[1])
expected = (
    "# OpenCreator Notifier\n"
    "# Managed by the OpenCreator Notifier plugin.\n"
    "[include /usr/data/opencreator/opencreator_notifier_data/moonraker-generated.conf]\n"
)

if path.is_file() and not path.is_symlink():
    if path.read_text(encoding="utf-8").replace("\r\n", "\n") == expected:
        path.unlink()
        try:
            path.parent.rmdir()
        except OSError:
            pass
        print("[OpenCreator Notifier] Legacy Moonraker include removed.")
    else:
        print("[OpenCreator Notifier] Unrecognized Moonraker include left untouched.")
PYREMOVE

# Remove only the obsolete Notifier include from Moonraker's main config.
"/usr/data/python-hf/bin/python3" - "$MOONRAKER_DATA_DIR/config/moonraker.conf" <<'PYINCLUDE'
from pathlib import Path
import sys

path = Path(sys.argv[1])
obsolete = "[include notifier/moonraker.conf]"

if not path.is_file() or path.is_symlink():
    print("Moonraker main config not found or not a regular file; skipped.")
else:
    original = path.read_text(encoding="utf-8")
    lines = original.splitlines(keepends=True)
    updated = [line for line in lines if line.strip() != obsolete]

    if len(updated) == len(lines):
        print("Obsolete Notifier include not present.")
    else:
        temp = path.with_name(path.name + ".notifier.tmp")
        temp.write_text("".join(updated), encoding="utf-8")
        temp.chmod(path.stat().st_mode & 0o777)
        temp.replace(path)
        print("Obsolete Notifier include removed.")
PYINCLUDE

echo "[OpenCreator Notifier] Removing plugin Python environment..."
if [ -d "$VENV" ]; then
    rm -rf "$VENV"
fi

echo "[OpenCreator Notifier] Configuration and plugin data preserved."
