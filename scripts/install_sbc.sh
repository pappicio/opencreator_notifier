#!/bin/sh
# Tunneled mode: the macros of the SBC are reported by a Klipper module that comes with its Mode Monitor. This only
# checks that it is there; nothing is installed on the SBC from here, no SSH. Never fatal for the plugin.
PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
BASE_PYTHON="/usr/data/python-hf/bin/python3"
H="$PLUGIN_DIR/app/sbc_install.py"
say() { if ( : > /dev/tty ) 2>/dev/null; then printf '%s\n' "$*" > /dev/tty; [ ! -t 1 ] || return 0; fi; printf '%s\n' "$*"; }

known() { sed -n "s/^$1=//p" "${OC_PEER_OUT:-/nonexistent}" 2>/dev/null || true; }    # answers given to oc-peer.sh
[ "$(known PEER)" != no ] || { echo "No SBC: only the Creator."; exit 0; }
SBC_IP="$(known HOST)"
[ -n "$SBC_IP" ] || SBC_IP="$("$BASE_PYTHON" -I "$H" detect 2>/dev/null)" || {
    echo "No SBC found: SoC-only installation."
    exit 0
}
if "$BASE_PYTHON" -I "$H" own "$SBC_IP"; then
    echo "SBC $SBC_IP runs its own notifier."
elif "$BASE_PYTHON" -I "$H" module "$SBC_IP"; then
    echo "SBC $SBC_IP: it reports its macros."
else
    say "NOTE: for the notifications of the macros in tunneled mode, update the Mode Monitor on the SBC ($SBC_IP):"
    say "  oc-plugin update oc-tunneled-mode-monitor"
fi
exit 0
