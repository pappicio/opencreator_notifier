#!/bin/sh
# OpenCreator Notifier - loader. The service itself is a native binary
# (Python/Apprise are started on demand only, to send, and not at all with an external Apprise server).
set -eu

PLUGIN_DIR="$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)"
# shellcheck source=/dev/null
. "$PLUGIN_DIR/scripts/env.sh"

if [ ! -f "$NATIVE" ]; then
    echo "[OpenCreator Notifier] Native binary missing: $NATIVE" >&2
    exit 1
fi
exec "$NATIVE"
