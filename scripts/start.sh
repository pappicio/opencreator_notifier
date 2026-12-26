#!/bin/sh
# OpenCreator Notifier - loader, on the Creator 5 and on the SBC. The service itself is a native binary
# (Python/Apprise are started on demand only, to send, and not at all with an external Apprise server).
set -eu

PLUGIN_DIR="$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)"
# shellcheck source=/dev/null
. "$PLUGIN_DIR/scripts/env.sh"

if [ ! -f "$NATIVE" ]; then
    echo "[OpenCreator Notifier] Native binary missing: $NATIVE" >&2
    exit 1
fi
if [ "$ON_SBC" = 1 ]; then
    export OC_ON_SBC=1 OC_DATA_DIR="$DATA_DIR" OC_CONFIG_DIR="$CONFIG_DIR" OC_API_CONFIG="$DATA_DIR/none" \
        OC_PY_SENDER="$VENV/bin/python" OC_PY_BASE="$BASE_PYTHON" OC_PLUGIN_ROOT="$PLUGIN_DIR" \
        OC_AVAHI_RESOLVER="$PLUGIN_DIR/scripts/resolve.sh" OC_MOONRAKER_URL="${OC_MOONRAKER_URL:-http://127.0.0.1:7125}"
fi
exec "$NATIVE"
