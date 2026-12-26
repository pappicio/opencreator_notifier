#!/bin/sh
# Tunneled integration: if an SBC (external Klipper host) answers, configure it
# over SSH. usage: install_sbc.sh [--update]   --update: no SSH if the SBC already has all this.
# Never fatal for the plugin.
PLUGIN_DIR="${OC_PLUGIN_DIR:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
BASE_PYTHON="/usr/data/python-hf/bin/python3"
H="$PLUGIN_DIR/app/sbc_install.py"

known() { sed -n "s/^$1=//p" "${OC_PEER_OUT:-/nonexistent}" 2>/dev/null || true; }    # answers given to oc-peer.sh
[ "$(known PEER)" != no ] || { echo "No SBC: only the Creator."; exit 0; }
SBC_IP="$(known HOST)"
[ -n "$SBC_IP" ] || SBC_IP="$("$BASE_PYTHON" -I "$H" detect 2>/dev/null)" || {
    echo "No SBC found: SoC-only installation."
    exit 0
}
if "$BASE_PYTHON" -I "$H" own "$SBC_IP" 2>/dev/null; then
    echo "SBC $SBC_IP runs its own notifier: in tunneled mode that one sends the notifications."
    exit 0
fi
if [ "${1:-}" = --update ] && "$BASE_PYTHON" -I "$H" current "$SBC_IP" 2>/dev/null; then
    echo "SBC $SBC_IP: already up to date, no SSH needed."
    exit 0
fi
echo "SBC found: $SBC_IP - configuring tunneled integration."

command -v ssh >/dev/null 2>&1 || { echo "WARNING: ssh client missing, SBC not configured."; exit 1; }
[ -r /dev/tty ] || { echo "WARNING: no terminal for SSH password, SBC not configured. Run: sh $0"; exit 1; }

U="$(known USER)"; P="$(known PORT)"
[ -n "$U" ] || { printf "SBC SSH user [pi]: " >/dev/tty; read -r U </dev/tty; U="${U:-pi}"; }
[ -n "$P" ] || { printf "SBC SSH port [22]: " >/dev/tty; read -r P </dev/tty; P="${P:-22}"; }
case "$P" in ''|*[!0-9]*) echo "WARNING: invalid port."; exit 1;; esac
case "$U" in ''|*[!A-Za-z0-9._-]*) echo "WARNING: invalid user."; exit 1;; esac

"$BASE_PYTHON" -I "$H" payload | ssh -p "$P" "$U@$SBC_IP" bash -s || { echo "WARNING: SBC configuration failed."; exit 1; }
"$BASE_PYTHON" -I "$H" done "$SBC_IP" 2>/dev/null || true
echo "SBC configured."
