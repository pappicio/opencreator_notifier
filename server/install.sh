#!/bin/sh
# Apprise server for OpenCreator Notifier, on any Linux machine with systemd (SBC, Raspberry, PC...). As your normal user:
#   curl -fsSL https://raw.githubusercontent.com/pappicio/opencreator_notifier/main/server/install.sh | sh
# Again to update. OC_PORT=8001 for another port. Remove:  sh ~/oc-apprise-server/install.sh remove
set -eu
RAW="https://raw.githubusercontent.com/pappicio/opencreator_notifier/main"
DIR="$HOME/oc-apprise-server"
UNIT=oc-apprise-server.service
PORT="${OC_PORT:-8000}"
APPRISE_VERSION="2.3.0"

[ ! -d /usr/data/opencreator ] || { echo "ERROR: this is the Creator. The server is for another machine."; exit 1; }
[ "$(id -u)" != 0 ] || { echo "ERROR: run it as your normal user (for example pi), not as root"; exit 1; }
command -v systemctl >/dev/null 2>&1 || { echo "ERROR: systemd is needed. Without it: docker run -d --restart unless-stopped -p 8000:8000 caronc/apprise"; exit 1; }

if [ "${1:-}" = remove ]; then
    sudo systemctl disable --now "$UNIT" 2>/dev/null || true
    sudo rm -f "/etc/systemd/system/$UNIT"
    sudo systemctl daemon-reload
    rm -rf "$DIR"
    echo "Apprise server removed."
    exit 0
fi
case "$PORT" in ''|*[!0-9]*) echo "ERROR: port not valid"; exit 1 ;; esac
command -v python3 >/dev/null 2>&1 || { echo "ERROR: python3 is needed"; exit 1; }

echo "[1/4] Files"
mkdir -p "$DIR"
SRC=""
case "$0" in */install.sh) SRC="$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)" ;; esac
get() {
    if [ -n "$SRC" ] && [ -f "$SRC/$1" ]; then [ "$SRC" = "$DIR" ] || cp "$SRC/$1" "$DIR/$1"; return; fi
    if [ -n "$SRC" ] && [ -f "$SRC/../$2" ]; then cp "$SRC/../$2" "$DIR/$1"; return; fi
    python3 -c 'import sys, urllib.request; d = urllib.request.urlopen(sys.argv[1], timeout=30).read(); open(sys.argv[2], "wb").write(d)' "$RAW/$2" "$DIR/$1"
}
get oc_apprise_server.py server/oc_apprise_server.py
get oc_sender.py app/oc_sender.py
get install.sh server/install.sh

echo "[2/4] Python environment"
if ! python3 -c "import ensurepip, venv" 2>/dev/null; then
    command -v apt-get >/dev/null 2>&1 || { echo "ERROR: install the Python venv module, then retry"; exit 1; }
    sudo apt-get update
    sudo apt-get install -y python3-venv
fi
[ -x "$DIR/venv/bin/python" ] || python3 -m venv "$DIR/venv"

echo "[3/4] Apprise $APPRISE_VERSION"
"$DIR/venv/bin/python" -m pip install -q "apprise==$APPRISE_VERSION"

echo "[4/4] Service"
T="$(mktemp)"
cat > "$T" <<EOF
[Unit]
Description=Apprise server for OpenCreator Notifier
After=network-online.target
Wants=network-online.target

[Service]
User=$(id -un)
Environment=OC_PORT=$PORT
ExecStart=$DIR/venv/bin/python $DIR/oc_apprise_server.py
Restart=always
RestartSec=5

[Install]
WantedBy=multi-user.target
EOF
sudo cp "$T" "/etc/systemd/system/$UNIT"
sudo chmod 644 "/etc/systemd/system/$UNIT"
rm -f "$T"
sudo systemctl daemon-reload
sudo systemctl enable "$UNIT"
sudo systemctl restart "$UNIT"
i=0
while [ $i -lt 10 ]; do
    if python3 -c 'import sys, urllib.request; urllib.request.urlopen("http://127.0.0.1:%s/status" % sys.argv[1], timeout=3)' "$PORT" 2>/dev/null; then
        IP="$(hostname -I 2>/dev/null | awk '{print $1}')"
        echo "Apprise server ready. In the notifier write:  http://${IP:-this machine}:$PORT"
        exit 0
    fi
    i=$((i + 1)); sleep 1
done
echo "ERROR: the server does not answer. Look at:  journalctl -u $UNIT -n 30"
exit 1
