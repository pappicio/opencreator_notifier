# Sourced by the other scripts: where things are on this machine (Creator 5 or SBC). Sets, does not run anything.
PLUGIN_DIR="${OC_PLUGIN_DIR:-$PLUGIN_DIR}"
if [ -d /usr/data/opencreator ]; then
    ON_SBC=0
    BASE_PYTHON=/usr/data/python-hf/bin/python3
    VENV=/usr/data/opencreator/sunrise-venv
    DATA_DIR=/usr/data/opencreator/opencreator_notifier_data
    CONFIG_DIR=/usr/data/opencreator/klipper/config
    NATIVE="$PLUGIN_DIR/scripts/oc-notifier"
    MY_NAME=opencreatorsoc.local
else
    ON_SBC=1
    BASE_PYTHON="$(command -v python3 || echo /usr/bin/python3)"
    VENV="$HOME/opencreator_notifier_venv"
    DATA_DIR="$HOME/printer_data/opencreator_notifier_data"
    CONFIG_DIR="${OC_CONFIG_DIR:-$HOME/printer_data/config}"
    MY_NAME=opencreatorsbc.local
    case "$(uname -m)" in
        aarch64|arm64) NATIVE="$PLUGIN_DIR/scripts/oc-notifier-aarch64" ;;
        armv6l|armv7l|armv8l) NATIVE="$PLUGIN_DIR/scripts/oc-notifier-arm" ;;
        x86_64) NATIVE="$PLUGIN_DIR/scripts/oc-notifier-x86_64" ;;
        *) NATIVE="$PLUGIN_DIR/scripts/oc-notifier-$(uname -m)" ;;
    esac
fi
APPRISE_VERSION="2.3.0"
