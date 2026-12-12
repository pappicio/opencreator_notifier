#!/bin/sh
# OpenCreator Notifier - loader. The service itself is the native binary
# scripts/oc-notifier (Python/Apprise are started on demand only, to send).
set -eu

PLUGIN_DIR="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
BIN="$PLUGIN_DIR/scripts/oc-notifier"
PYTHON="/usr/data/opencreator/sunrise-venv/bin/python"

if [ ! -f "$BIN" ]; then
    echo "[OpenCreator Notifier] Native binary missing: $BIN (build it with 'make')." >&2
    exit 1
fi
# scp/zip may strip the exec bit
[ -x "$BIN" ] || chmod +x "$BIN" 2>/dev/null || true

if [ ! -x "$PYTHON" ]; then
    echo "[OpenCreator Notifier] Warning: Python environment missing: $PYTHON (notifications cannot be sent)." >&2
fi

exec "$BIN"
