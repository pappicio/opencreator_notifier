#!/usr/bin/env bash
set -Eeuo pipefail

# OpenCreator Notifier - Tunneled Klipper integration
# Run this installer on the remote Klipper host (Raspberry Pi, Radxa, or Linux).

PLUGIN_DIR="/usr/data/opencreator/plugins/opencreator_notifier"
REMOTE_MODULE="${PLUGIN_DIR}/klippy/oc_notifier.py"
REMOTE_SECRETS="/usr/data/opencreator/opencreator_notifier_data/moonraker.secrets"
REMOTE_API_CONFIG="/usr/data/opencreator/api-server.json"

say() { printf '\n%s\n' "$*"; }
die() { printf '\nERROR: %s\n' "$*" >&2; exit 1; }
need() { command -v "$1" >/dev/null 2>&1 || die "Required command not found: $1"; }

for cmd in ssh python3 find grep cp mkdir awk; do need "$cmd"; done

say "OpenCreator Notifier - Tunneled Integration"

# Use the standard Klipper configuration directory.
CONFIG_DIR="${HOME}/printer_data/config"
PRINTER_CFG="${CONFIG_DIR}/printer.cfg"
MY_PRINTER_CFG="${CONFIG_DIR}/my-printer.cfg"
BASE_CFG="${CONFIG_DIR}/printer.base.cfg"

[[ -d "$CONFIG_DIR" ]] || die "Klipper config directory not found: $CONFIG_DIR"
[[ -f "$PRINTER_CFG" ]] || die "printer.cfg not found: $PRINTER_CFG"

MODE_MONITOR_CONFIG="${CONFIG_DIR}/config.json"

# Reuse creator_ip from Mode Monitor when present. Otherwise ask and save it there.
CREATOR_IP=""
if [[ -f "$MODE_MONITOR_CONFIG" ]]; then
    CREATOR_IP="$(python3 - "$MODE_MONITOR_CONFIG" <<'PY'
import json, sys
try:
    with open(sys.argv[1], encoding="utf-8") as f:
        data = json.load(f)
    value = data.get("creator_ip", "")
    if isinstance(value, str):
        print(value.strip())
except Exception:
    pass
PY
)"
fi

if [[ -z "$CREATOR_IP" ]]; then
    read -r -p "Creator 5 name or IP [opencreatorsoc.local]: " CREATOR_IP
    CREATOR_IP="${CREATOR_IP:-opencreatorsoc.local}"
    python3 - "$MODE_MONITOR_CONFIG" "$CREATOR_IP" <<'PY'
import json, os, re, sys
path, value = sys.argv[1:3]
if not re.fullmatch(r"[A-Za-z0-9-]+(\.[A-Za-z0-9-]+)*", value):
    raise SystemExit("Invalid Creator 5 name or IP")
data = {}
if os.path.exists(path):
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
if not isinstance(data, dict):
    raise SystemExit("Mode Monitor config is not a JSON object; refusing to overwrite it")
data["creator_ip"] = value
os.makedirs(os.path.dirname(path), exist_ok=True)
tmp = path + ".tmp"
with open(tmp, "w", encoding="utf-8") as f:
    json.dump(data, f, indent=2)
    f.write("\n")
os.replace(tmp, path)
PY
fi

python3 - "$CREATOR_IP" <<'PY'
import re, sys
if not re.fullmatch(r"[A-Za-z0-9-]+(\.[A-Za-z0-9-]+)*", sys.argv[1]):
    raise SystemExit("Invalid creator_ip in Mode Monitor config")
PY

say "Creator 5: ${CREATOR_IP}"
say "Klipper config: ${MY_PRINTER_CFG}"

# Derive Klipper extras from the same user's home directory.
USER_HOME="$HOME"
STANDARD_EXTRAS="${USER_HOME}/klipper/klippy/extras"

if [[ -d "$STANDARD_EXTRAS" ]]; then
    KLIPPY_EXTRAS="$STANDARD_EXTRAS"
else
    say "Standard Klipper extras directory not found: ${STANDARD_EXTRAS}"
    read -r -p "Enter the full path to Klipper's klippy/extras directory: " KLIPPY_EXTRAS
    [[ -d "$KLIPPY_EXTRAS" ]] || die "Klipper extras directory not found"
    [[ "$(basename "$KLIPPY_EXTRAS")" == "extras" && "$(basename "$(dirname "$KLIPPY_EXTRAS")")" == "klippy" ]] \
        || die "The path must end in klippy/extras."
fi

say "Klipper extras: ${KLIPPY_EXTRAS}"

read -r -p "Creator 5 SSH username [root]: " SSH_USER
SSH_USER="${SSH_USER:-root}"
read -r -p "Creator 5 SSH port [22]: " SSH_PORT
SSH_PORT="${SSH_PORT:-22}"
[[ "$SSH_PORT" =~ ^[0-9]+$ ]] || die "Invalid SSH port"
SSH_TARGET="${SSH_USER}@${CREATOR_IP}"
SSH_OPTS=(-p "$SSH_PORT" -o ConnectTimeout=10 -o ServerAliveInterval=5)

say "Connecting to ${SSH_TARGET}. SSH will prompt for the password if needed."

WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT
umask 077

# One SSH session fetches the tested module, the relay token, and the authorized remote_host.
# Provider credentials are never transferred.
REMOTE_EXPORT_CMD="/usr/data/python-hf/bin/python3 -c 'import base64,json; m=open(\"$REMOTE_MODULE\",\"rb\").read(); s=json.load(open(\"$REMOTE_SECRETS\")); a=json.load(open(\"$REMOTE_API_CONFIG\")); print(json.dumps({\"module\":base64.b64encode(m).decode(\"ascii\"),\"token\":s[\"opencreator_notifier\"][\"_relay_token\"],\"remote_host\":a.get(\"remote_host\",\"\")}))'"
ssh "${SSH_OPTS[@]}" "$SSH_TARGET" "$REMOTE_EXPORT_CMD" > "$WORK_DIR/creator-export.json" \
    || die "SSH export failed. Check SSH access and OpenCreator Notifier installation."

python3 - "$WORK_DIR/creator-export.json" "$WORK_DIR/oc_notifier.py" "$WORK_DIR/relay-token" <<'PY'
import base64, json, pathlib, sys
source, module_path, token_path = sys.argv[1:4]
with open(source, encoding="utf-8") as f:
    data = json.load(f)
module = base64.b64decode(data["module"], validate=True)
token = data["token"]
if not module or not isinstance(token, str) or len(token) < 32:
    raise SystemExit("Creator export is incomplete")
pathlib.Path(module_path).write_bytes(module)
pathlib.Path(token_path).write_text(token, encoding="ascii")
pathlib.Path(source).write_text(json.dumps({"remote_host": data.get("remote_host", "")}), encoding="utf-8")
PY

REMOTE_HOST="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1])).get("remote_host",""))' "$WORK_DIR/creator-export.json")"
# remote_host and creator_ip may be names: compare addresses.
resolve_ipv4() { getent ahostsv4 "$1" 2>/dev/null | awk 'NR==1{print $1}' || true; }
if [[ -n "$REMOTE_HOST" ]]; then
    RESOLVED="$(resolve_ipv4 "$REMOTE_HOST")"
    REMOTE_HOST="${RESOLVED:-$REMOTE_HOST}"
fi
LOCAL_SOURCE_IP=""
if command -v ip >/dev/null 2>&1; then
    LOCAL_SOURCE_IP="$(ip route get "$(resolve_ipv4 "$CREATOR_IP")" 2>/dev/null | awk '{for(i=1;i<=NF;i++) if($i=="src"){print $(i+1); exit}}' || true)"
fi
if [[ -n "$REMOTE_HOST" && -n "$LOCAL_SOURCE_IP" && "$LOCAL_SOURCE_IP" != "$REMOTE_HOST" ]]; then
    say "WARNING: Creator 5 authorizes remote_host=${REMOTE_HOST}, but this host reaches it from ${LOCAL_SOURCE_IP}."
    read -r -p "Continue anyway? [y/N]: " answer
    [[ "$answer" =~ ^[Yy]$ ]] || exit 1
fi

TOKEN="$(cat "$WORK_DIR/relay-token")"
[[ "$TOKEN" =~ ^[A-Za-z0-9_-]{32,}$ ]] || die "Creator relay token is missing or has an unexpected format"

STAMP="$(date +%Y%m%d-%H%M%S)"
mkdir -p "${CONFIG_DIR}/backup" "$KLIPPY_EXTRAS" "${CONFIG_DIR}/oc_notifier" "${CONFIG_DIR}/notifier"
BACKUP_DIR="$(mktemp -d "${CONFIG_DIR}/backup/oc-notifier-tunneled-${STAMP}-XXXXXX")"

# Back up only the files this installer is about to touch.
for file in "$BASE_CFG" "$PRINTER_CFG" "$MY_PRINTER_CFG" \
            "$KLIPPY_EXTRAS/oc_notifier.py" \
            "$CONFIG_DIR/oc_notifier.cfg" "$CONFIG_DIR/oc_notifier/relay.json"; do
    if [[ -e "$file" ]]; then
        cp -a "$file" "$BACKUP_DIR/"
    fi
done

cp "$WORK_DIR/oc_notifier.py" "$KLIPPY_EXTRAS/oc_notifier.py"

python3 - "$CONFIG_DIR/oc_notifier/relay.json" "$TOKEN" <<'PY'
import json, os, sys
path, token = sys.argv[1:3]
tmp = path + ".tmp"
with open(tmp, "w", encoding="utf-8") as f:
    json.dump({"opencreator_notifier": {"_relay_token": token}}, f)
    f.write("\n")
os.replace(tmp, path)
PY
unset TOKEN

cat > "$CONFIG_DIR/oc_notifier.cfg" <<EOF
# OpenCreator Notifier - Tunneled integration
[oc_notifier]
backend_url: http://${CREATOR_IP}:8888/api/macro-event
remote_mode: True
relay_token_file: ${CONFIG_DIR}/oc_notifier/relay.json

# Custom macros copied from the Creator 5 (SoC mode); optional include.
[include notifier/notifier.cf[g]]
EOF

# Keep this integration's include in my-printer.cfg, not printer.base.cfg.
CONFIG_DIR="$CONFIG_DIR" python3 - <<'PYCONFIG'
import os
import re
from pathlib import Path

config = Path(os.environ["CONFIG_DIR"])
base = config / "printer.base.cfg"
my_cfg = config / "my-printer.cfg"
printer_cfg = config / "printer.cfg"

def read(path):
    return path.read_text(encoding="utf-8").splitlines(keepends=True) if path.exists() else []

def is_include(line, name):
    return bool(re.match(
        rf"^\s*\[include\s+{re.escape(name)}\]\s*(?:[#;].*)?$",
        line.rstrip("\r\n"),
    ))

# Remove only this plugin's legacy include from printer.base.cfg.
if base.is_file():
    lines = read(base)
    updated = [line for line in lines if not is_include(line, "oc_notifier.cfg")]
    if updated != lines:
        base.write_text("".join(updated), encoding="utf-8")
        print(f"Removed legacy Notifier include from {base}")

# Ensure exactly one Notifier include in my-printer.cfg.
lines = read(my_cfg)
updated = []
found = False
for line in lines:
    if is_include(line, "oc_notifier.cfg"):
        if not found:
            updated.append("[include oc_notifier.cfg]\n")
            found = True
    else:
        updated.append(line)

if not found:
    if updated and updated[-1].strip():
        updated.append("\n")
    updated.append("[include oc_notifier.cfg]\n")

my_cfg.write_text("".join(updated), encoding="utf-8")
print(f"Updated {my_cfg}")

# Ensure exactly one shared include immediately before SAVE_CONFIG.
lines = read(printer_cfg)
include = "[include my-printer.cfg]\n"
updated = [line for line in lines if not is_include(line, "my-printer.cfg")]

save_index = next(
    (i for i, line in enumerate(updated) if "SAVE_CONFIG" in line),
    None,
)
if save_index is None:
    if updated and updated[-1].strip():
        updated.append("\n")
    updated.append(include)
else:
    updated.insert(save_index, include)

printer_cfg.write_text("".join(updated), encoding="utf-8")
print(f"Updated {printer_cfg}")
PYCONFIG

# Verify the managed configuration and module are present.
grep -Eq '^[[:space:]]*\[oc_notifier\][[:space:]]*$' "$CONFIG_DIR/oc_notifier.cfg" \
    || die "Notifier Klipper section verification failed"
grep -Eq '^[[:space:]]*remote_mode:[[:space:]]*True[[:space:]]*$' "$CONFIG_DIR/oc_notifier.cfg" \
    || die "Remote mode verification failed"
grep -Eq '^[[:space:]]*\[include[[:space:]]+oc_notifier\.cfg[[:space:]]*\]' "$MY_PRINTER_CFG" \
    || die "my-printer.cfg Notifier include verification failed"
grep -Eq '^[[:space:]]*\[include[[:space:]]+my-printer\.cfg[[:space:]]*\]' "$PRINTER_CFG" \
    || die "printer.cfg shared include verification failed"
[[ -s "$KLIPPY_EXTRAS/oc_notifier.py" && -s "$CONFIG_DIR/oc_notifier/relay.json" ]] \
    || die "Installed module or relay token file is missing"

say "Installation completed."
say "Backup: ${BACKUP_DIR}"
say "Klipper config: ${MY_PRINTER_CFG}"
say "Notifier module: ${KLIPPY_EXTRAS}/oc_notifier.py"
say "Notifier config: ${CONFIG_DIR}/oc_notifier.cfg"
say "Relay token stored locally; it was not displayed."
say
read -r -p "Restart Klipper now? [Y/n]: " restart_answer
if [[ -z "$restart_answer" || "$restart_answer" =~ ^[Yy]$ ]]; then
    command -v systemctl >/dev/null 2>&1 || die "systemctl not found."
    sudo systemctl daemon-reload
    sudo systemctl restart klipper
    say "Klipper restarted."
else
    say "Klipper restart skipped. The integration will not be active until Klipper is restarted."
fi
