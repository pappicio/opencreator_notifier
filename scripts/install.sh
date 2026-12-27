#!/bin/sh
set -eu

PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
# oc-plugin shows the output only at the end: what must be seen now goes to the terminal
now() { if ( : < /dev/tty > /dev/tty ) 2>/dev/null; then printf '%s\n' "$*" > /dev/tty; fi; }

. "$PLUGIN_DIR/scripts/env.sh"      # where things are; stops on the SBC

# There is one for the SBC too, and only one of the two is installed. An update only says it.
[ "${1:-}" = --update ] || now "Looking for a notifier on the SBC..."
OC_PLUGIN_DIR="$PLUGIN_DIR" sh "$PLUGIN_DIR/scripts/oc-side.sh" only oc-tunneled-notifier "OC Notifier" 8888 "${1:-}"

now "Checking the other machine (mDNS, API Server, Mode Monitor)..."
OC_PEER_OUT="$(mktemp 2>/dev/null || echo "/tmp/oc-peer.$$")"; export OC_PEER_OUT    # its answers, for the SBC step below
# Other side (SoC / SBC), mDNS, API Server and Mode Monitor: asks, and installs only what is missing. Never fatal.
OC_PEER_KEEP=1 sh "$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/scripts/oc-peer.sh" soc "${1:-}" || true
# Here, or on the SBC? With 256 MB of memory there; without an SBC it stays here, with Apprise on another machine
if [ "${1:-}" != --update ]; then
    OC_SBC_NOTE="The SBC has to stay on" sh "$PLUGIN_DIR/scripts/oc-side.sh" choose oc-tunneled-notifier "OC Notifier" 8888 --small-ok ||
        { rm -f "$OC_PEER_OUT"; exit 1; }
fi

# Apprise: the question first, then everything that takes time. Updates ask nothing
if [ "${1:-}" != --update ]; then
    A="$(mktemp)"
    OC_PLUGIN_DIR="$PLUGIN_DIR" sh "$PLUGIN_DIR/scripts/apprise_setup.sh" --ask "$A" || { rm -f "$A"; exit 1; }
    OC_APPRISE="$(sed -n 1p "$A")"; OC_APPRISE_ASKED="$(sed -n 2p "$A")"; rm -f "$A"
    export OC_APPRISE OC_APPRISE_ASKED
fi

# opencreator-mdns provides opencreatorsoc.local / opencreatorsbc.local.
# New install: required. Update of an installed plugin: only a warning.
PLUGINS_DIR="$(dirname -- "${OC_PLUGIN_DIR:-/usr/data/opencreator/plugins/this}")"
if [ ! -f "$PLUGINS_DIR/opencreator-mdns/opencreator-plugin.json" ]; then
    if [ "${1:-}" = "--update" ]; then
        echo "WARNING: opencreator-mdns is not installed. Install it with:"
        echo "  oc-plugin install https://github.com/pappicio/opencreator-mdns"
    else
        echo "ERROR: opencreator-mdns is required. Install it first, then retry:"
        echo "  oc-plugin install https://github.com/pappicio/opencreator-mdns"
        exit 1
    fi
fi

LEGACY_DATA_DIR="$PLUGIN_DIR/data"
CURRENT_STEP="Starting installer"

trap 'rc=$?; if [ "$rc" -ne 0 ]; then echo ""; echo "[FAILED] $CURRENT_STEP (exit code: $rc)"; echo "Installation aborted."; fi' 0

echo ""
echo "=========================================="
echo "       OpenCreator Notifier Installer"
echo "=========================================="
echo "Plugin directory: $PLUGIN_DIR"
echo ""

CURRENT_STEP="Checking native binary"
if [ ! -f "$NATIVE" ]; then
    echo "ERROR: native binary missing: $NATIVE" >&2
    echo "Build it first: sh build.sh" >&2
    exit 1
fi

CURRENT_STEP="Checking system requirements"
echo "[1/6] Checking system requirements..."

if [ ! -x "$BASE_PYTHON" ]; then
    echo "ERROR: Python not found: $BASE_PYTHON" >&2
    exit 1
fi

"$BASE_PYTHON" --version
echo "Python executable: $BASE_PYTHON"
echo "[SUCCESS] System requirements checked."
echo ""

CURRENT_STEP="Preparing plugin directories"
echo "[2/6] Preparing plugin directories..."

mkdir -p "$DATA_DIR" "$PLUGIN_DIR/backup"
echo "Persistent data directory: $DATA_DIR"
echo "Backup directory: $PLUGIN_DIR/backup"

for file in config.json monitor-state.json moonraker.secrets moonraker-generated.conf; do
    SOURCE_FILE="$LEGACY_DATA_DIR/$file"
    TARGET_FILE="$DATA_DIR/$file"

    if [ -f "$SOURCE_FILE" ]; then
        if [ ! -e "$TARGET_FILE" ] && [ ! -L "$TARGET_FILE" ]; then
            if cp -p "$SOURCE_FILE" "$TARGET_FILE"; then
                echo "Migrated: $file"
            else
                echo "WARNING: Could not copy $file"
            fi
        else
            echo "Preserved existing destination: $file"
        fi
    fi
done

# The legacy directory must not survive installation.
if [ -d "$LEGACY_DATA_DIR" ] && [ ! -L "$LEGACY_DATA_DIR" ]; then
    rm -rf "$LEGACY_DATA_DIR" || {
        echo "ERROR: Could not remove legacy data directory."
        exit 1
    }
    echo "Legacy data directory removed."
fi


echo "[SUCCESS] Persistent data directory ready."
echo ""

CURRENT_STEP="Removing legacy links and includes"
echo "[3/6] Removing legacy links and includes..."
OC_PLUGIN_DIR="$PLUGIN_DIR" "$BASE_PYTHON" "$PLUGIN_DIR/app/cleanup_legacy.py"
echo "[SUCCESS] Legacy cleanup completed."
echo ""

CURRENT_STEP="Setting up Apprise"
echo "[4/6] Setting up Apprise..."
# on this machine, or an external server: asked at the first install, kept at every update
OC_PLUGIN_DIR="$PLUGIN_DIR" sh "$PLUGIN_DIR/scripts/apprise_setup.sh" ${1:+"$1"}
echo "[SUCCESS] Apprise ready."
echo ""

CURRENT_STEP="Completing installation"
now "Completing the installation..."
echo "[5/6] Completing installation..."

NAVI="$CONFIG_DIR/.theme/navi.json" NAVI_HOST="$MY_NAME" "$BASE_PYTHON" -I "$PLUGIN_DIR/scripts/oc_navi.py" add "OC Notifier" 8888 "/" "M12,8A4,4 0 1,0 12,16A4,4 0 1,0 12,8M12,2A10,10 0 1,0 12,22A10,10 0 0,0 12,2Z" 91 ||
    echo "WARNING: Mainsail menu not changed."
echo "[SUCCESS] Plugin ready."
echo ""

CURRENT_STEP="SBC tunneled integration"
echo "[6/6] SBC tunneled integration..."
# new install: the next copy of the custom macros starts from what both machines have
[ "${1:-}" = --update ] || rm -f "$DATA_DIR/sbc-macros"
OC_PLUGIN_DIR="$PLUGIN_DIR" sh "$PLUGIN_DIR/scripts/install_sbc.sh" "${1:-}" ||
    echo "WARNING: SBC not configured (SoC install is complete)."
rm -f "$OC_PEER_OUT"
echo ""
echo "Web page: http://$MY_NAME:8888/"
echo "Plugin: $PLUGIN_DIR"
echo ""
echo "=========================================="
echo " INSTALLATION COMPLETED SUCCESSFULLY"
echo "=========================================="
echo ""

trap - 0
