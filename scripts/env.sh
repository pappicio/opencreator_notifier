#!/bin/sh
# Sourced by the other scripts: where things are on the Creator 5.
# shellcheck disable=SC2034
PLUGIN_DIR="${OC_PLUGIN_DIR:-$PLUGIN_DIR}"
SBC_PLUGIN=https://github.com/pappicio/oc-tunneled-notifier
if [ ! -d /usr/data/opencreator ]; then
    T=/dev/stdout; if ( : > /dev/tty ) 2>/dev/null; then T=/dev/tty; fi
    cat > "$T" <<EOF
ERROR: this plugin is for the printer. The SBC has its own (the settings are kept):
  oc-plugin remove opencreator_notifier --keep-data
  oc-plugin install $SBC_PLUGIN
EOF
    exit 1
fi
BASE_PYTHON=/usr/data/python-hf/bin/python3
VENV=/usr/data/opencreator/sunrise-venv
DATA_DIR=/usr/data/opencreator/opencreator_notifier_data
CONFIG_DIR=/usr/data/opencreator/klipper/config
NATIVE="$PLUGIN_DIR/scripts/oc-notifier"
MY_NAME="$(ip -4 route get 192.0.2.1 2>/dev/null | sed -n 's/.* src \([0-9.]*\).*/\1/p' | head -n 1)"
APPRISE_VERSION="2.3.0"
# 256 MB printers: Apprise does not fit here, only an external server
MEM="$(awk '/^MemTotal/{print int($2/1024)}' /proc/meminfo 2>/dev/null || echo 999)"
if [ "${MEM:-999}" -lt 300 ]; then SMALL=1; else SMALL=0; fi
