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

echo "[OpenCreator Notifier] Configuration, custom macros and plugin data preserved."
