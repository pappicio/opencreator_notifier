#!/bin/sh
set -eu

PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
BASE_PYTHON="/usr/data/python-hf/bin/python3"
VENV="/usr/data/opencreator/sunrise-venv"

# oc-plugin removes its own links and includes; this only clears old leftovers.
OC_PLUGIN_DIR="$PLUGIN_DIR" "$BASE_PYTHON" "$PLUGIN_DIR/app/cleanup_legacy.py" ||
    echo "[OpenCreator Notifier] WARNING: legacy cleanup failed."

echo "[OpenCreator Notifier] Removing plugin Python environment..."
if [ -d "$VENV" ]; then
    rm -rf "$VENV"
fi

"/usr/data/python-hf/bin/python3" -I "$PLUGIN_DIR/scripts/oc_navi.py" remove "OC Notifier" 8888 "/" "M12,8A4,4 0 1,0 12,16A4,4 0 1,0 12,8M12,2A10,10 0 1,0 12,22A10,10 0 0,0 12,2Z" 91 ||
    echo "WARNING: Mainsail menu not changed."

echo "[OpenCreator Notifier] Configuration, custom macros and plugin data preserved."
