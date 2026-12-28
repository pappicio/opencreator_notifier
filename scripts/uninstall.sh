#!/bin/sh
set -eu

PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
[ -d /usr/data/opencreator ] || { rm -rf "$HOME/opencreator_notifier_venv"; exit 0; }    # 0.9.x on the SBC
. "$PLUGIN_DIR/scripts/env.sh"

# oc-plugin removes its own links and includes; this only clears old leftovers.
OC_PLUGIN_DIR="$PLUGIN_DIR" "$BASE_PYTHON" "$PLUGIN_DIR/app/cleanup_legacy.py" ||
    echo "[OpenCreator Notifier] WARNING: legacy cleanup failed."

echo "[OpenCreator Notifier] Removing plugin Python environment..."
if [ -d "$VENV" ]; then
    rm -rf "$VENV"
fi

NAVI="$CONFIG_DIR/.theme/navi.json" NAVI_HOST="$MY_NAME" "$BASE_PYTHON" -I "$PLUGIN_DIR/scripts/oc_navi.py" remove "OC Notifier" 8888 "/" "M12,8A4,4 0 1,0 12,16A4,4 0 1,0 12,8M12,2A10,10 0 1,0 12,22A10,10 0 0,0 12,2Z" 91 ||
    echo "WARNING: Mainsail menu not changed."

SCREEN_CMD=/usr/data/opencreator/bridge/cmd/oc-happyscreen      # its page on the touchscreen
[ ! -x "$SCREEN_CMD" ] || "$SCREEN_CMD" --own remove opencreator_notifier || true

echo "[OpenCreator Notifier] Configuration, custom macros and plugin data preserved."
