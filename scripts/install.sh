#!/bin/sh
set -eu

OC_PEER_OUT="$(mktemp 2>/dev/null || echo "/tmp/oc-peer.$$")"; export OC_PEER_OUT    # its answers, for the SBC step below
# Other side (SoC / SBC), mDNS, API Server and Mode Monitor: asks, and installs only what is missing. Never fatal.
sh "$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/scripts/oc-peer.sh" soc "${1:-}" || true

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

PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
BASE_PYTHON="/usr/data/python-hf/bin/python3"
VENV="/usr/data/opencreator/sunrise-venv"
APPRISE_VERSION="2.3.0"
DATA_DIR="/usr/data/opencreator/opencreator_notifier_data"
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
if [ ! -f "$PLUGIN_DIR/scripts/oc-notifier" ]; then
    echo "ERROR: native binary missing: $PLUGIN_DIR/scripts/oc-notifier" >&2
    echo "Build it first: make CROSS_COMPILE=<toolchain>/mips-xburst2-linux-gnu-" >&2
    exit 1
fi
chmod +x "$PLUGIN_DIR/scripts/oc-notifier" 2>/dev/null || true

CURRENT_STEP="Checking system requirements"
echo "[1/8] Checking system requirements..."

if [ ! -x "$BASE_PYTHON" ]; then
    echo "ERROR: Python not found: $BASE_PYTHON" >&2
    exit 1
fi

"$BASE_PYTHON" --version
echo "Python executable: $BASE_PYTHON"
echo "[SUCCESS] System requirements checked."
echo ""

CURRENT_STEP="Preparing plugin directories"
echo "[2/8] Preparing plugin directories..."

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
echo "[3/8] Removing legacy links and includes..."
OC_PLUGIN_DIR="$PLUGIN_DIR" "$BASE_PYTHON" "$PLUGIN_DIR/app/cleanup_legacy.py"
echo "[SUCCESS] Legacy cleanup completed."
echo ""

CURRENT_STEP="Creating Python virtual environment"
echo "[4/8] Creating Python virtual environment..."

mkdir -p "$(dirname "$VENV")"

if [ -L "$VENV" ]; then
    echo "ERROR: Virtual environment path must not be a symlink: $VENV" >&2
    exit 1
fi

if [ -x "$VENV/bin/python" ] && "$VENV/bin/python" -c "import sys" >/dev/null 2>&1; then
    echo "Existing Python environment found: $VENV"
elif [ -e "$VENV" ]; then
    echo "ERROR: Invalid environment path already exists: $VENV" >&2
    echo "It was left untouched. Inspect it before retrying." >&2
    exit 1
else
    echo "Creating environment: $VENV"
    "$BASE_PYTHON" -m venv "$VENV"
fi

"$VENV/bin/python" --version
echo "[SUCCESS] Python virtual environment ready."
echo ""

CURRENT_STEP="Installing Apprise and dependencies"
echo "[5/8] Installing Apprise and dependencies..."

if "$VENV/bin/python" -c \
    "import apprise; assert apprise.__version__ == '$APPRISE_VERSION'" \
    >/dev/null 2>&1; then
    echo "Apprise $APPRISE_VERSION is already installed."
else
    echo "Preparing pip..."
    "$VENV/bin/python" -m ensurepip --upgrade

    echo ""
    echo "Installing Apprise $APPRISE_VERSION..."
    # PyYAML has no ready package for MIPS: pip would build it here, with Cython, and can run out of
    # memory. wheels/ has it in pure Python. Nothing is ever compiled on the printer.
    "$VENV/bin/python" -m pip install --only-binary :all: --find-links "$PLUGIN_DIR/wheels" \
        "apprise==$APPRISE_VERSION"
fi

echo "[SUCCESS] Apprise installation completed."
echo ""

CURRENT_STEP="Verifying installed packages"
echo "[6/8] Verifying installed packages..."

"$VENV/bin/python" - <<'PYVERIFY'
import apprise
import requests

print("Apprise version:", apprise.__version__)
print("Requests version:", requests.__version__)

if apprise.__version__ != "2.3.0":
    raise SystemExit("Unexpected Apprise version.")
PYVERIFY

echo "[SUCCESS] Package verification passed."
echo ""

CURRENT_STEP="Completing installation"
echo "[7/8] Completing installation..."

"/usr/data/python-hf/bin/python3" -I "$PLUGIN_DIR/scripts/oc_navi.py" add "OC Notifier" 8888 "/" "M12,8A4,4 0 1,0 12,16A4,4 0 1,0 12,8M12,2A10,10 0 1,0 12,22A10,10 0 0,0 12,2Z" 91 ||
    echo "WARNING: Mainsail menu not changed."
echo "[SUCCESS] Plugin ready."
echo ""

CURRENT_STEP="SBC tunneled integration"
echo "[8/8] SBC tunneled integration..."
OC_PLUGIN_DIR="$PLUGIN_DIR" sh "$PLUGIN_DIR/scripts/install_sbc.sh" ||
    echo "WARNING: SBC not configured (SoC install is complete)."
rm -f "$OC_PEER_OUT"
echo ""
echo "Web page: http://opencreatorsoc.local:8888/"
echo "Plugin: $PLUGIN_DIR"
echo "Virtual environment: $VENV"
echo "Apprise: $APPRISE_VERSION"
echo ""
echo "=========================================="
echo " INSTALLATION COMPLETED SUCCESSFULLY"
echo "=========================================="
echo ""

trap - 0
