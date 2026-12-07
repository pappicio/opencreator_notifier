#!/usr/bin/env bash
set -Eeuo pipefail

# OpenCreator Notifier - Tunneled Klipper integration
# Run this installer on the remote Klipper host (Raspberry Pi, Radxa, Orange Pi, or Linux).

PLUGIN_DIR="/usr/data/opencreator/plugins/opencreator_notifier"
REMOTE_MODULE="${PLUGIN_DIR}/klippy/oc_notifier.py"
REMOTE_SECRETS="/usr/data/opencreator/opencreator_notifier_data/moonraker.secrets"
REMOTE_API_CONFIG="/usr/data/opencreator/api-server.json"

say() { printf '\n%s\n' "$*"; }
die() { printf '\nERROR: %s\n' "$*" >&2; exit 1; }
need() { command -v "$1" >/dev/null 2>&1 || die "Required command not found: $1"; }

for cmd in ssh python3 find grep cp mkdir awk rm; do need "$cmd"; done

say "OpenCreator Notifier - Tunneled Integration"

# Use the standard Klipper configuration directory.
CONFIG_DIR="${HOME}/printer_data/config"
PRINTER_CFG="${CONFIG_DIR}/printer.cfg"
MY_PRINTER_CFG="${CONFIG_DIR}/my-printer.cfg"
BASE_CFG="${CONFIG_DIR}/printer.base.cfg"
STANDALONE_CFG="${CONFIG_DIR}/oc_notifier.cfg"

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

resolve_ipv4() {
    local host="$1"
    local ip=""
    ip="$(getent ahostsv4 "$host" 2>/dev/null | awk 'NR==1{print $1}' || true)"
    if [[ -z "$ip" ]]; then
        ip="$(python3 - "$host" <<'PY' 2>/dev/null || true
import socket, sys
try:
    infos = socket.getaddrinfo(sys.argv[1], None, socket.AF_INET, socket.SOCK_STREAM)
    if infos:
        print(infos[0][4][0])
except Exception:
    pass
PY
)"
    fi
    printf '%s' "$ip"
}

CREATOR_RESOLVED_IP="$(resolve_ipv4 "$CREATOR_IP")"
[[ -n "$CREATOR_RESOLVED_IP" ]] || die "Unable to resolve IPv4 address for Creator 5 host: ${CREATOR_IP}"

BACKEND_URL="http://${CREATOR_RESOLVED_IP}:8888/api/macro-event"

say "Creator 5 host: ${CREATOR_IP} (IP: ${CREATOR_RESOLVED_IP})"
say "Backend URL: ${BACKEND_URL}"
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

read -r -p "Creator 5 SSH username [opencreator]: " SSH_USER
SSH_USER="${SSH_USER:-opencreator}"
read -r -p "Creator 5 SSH port [22]: " SSH_PORT
SSH_PORT="${SSH_PORT:-22}"
[[ "$SSH_PORT" =~ ^[0-9]+$ ]] || die "Invalid SSH port"
SSH_TARGET="${SSH_USER}@${CREATOR_RESOLVED_IP}"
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
if [[ -n "$REMOTE_HOST" ]]; then
    RESOLVED="$(resolve_ipv4 "$REMOTE_HOST")"
    REMOTE_HOST="${RESOLVED:-$REMOTE_HOST}"
fi
LOCAL_SOURCE_IP=""
if command -v ip >/dev/null 2>&1; then
    LOCAL_SOURCE_IP="$(ip route get "$CREATOR_RESOLVED_IP" 2>/dev/null | awk '{for(i=1;i<=NF;i++) if($i=="src"){print $(i+1); exit}}' || true)"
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

# Back up only the files this installer is about to touch (never oc_notifier.cfg).
for file in "$BASE_CFG" "$PRINTER_CFG" "$MY_PRINTER_CFG" \
            "$KLIPPY_EXTRAS/oc_notifier.py" \
            "$CONFIG_DIR/oc_notifier/relay.json"; do
    if [[ -e "$file" ]]; then
        cp -a "$file" "$BACKUP_DIR/"
    fi
done

# Destroy oc_notifier.cfg without backing it up.
rm -f "$STANDALONE_CFG"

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

NOTIFIER_BLOCK="# OpenCreator Notifier - Tunneled integration
[oc_notifier]
backend_url: ${BACKEND_URL}
remote_mode: True
relay_token_file: ${CONFIG_DIR}/oc_notifier/relay.json

# Custom macros copied from the Creator 5 (SoC mode); optional include.
[include notifier/notifier.cf[g]]
"

# Remove [include oc_notifier.cfg] only from *.cfg files (excluding backup and .conflict),
# strip any existing [oc_notifier] block, and recreate the block fresh in my-printer.cfg.
CONFIG_DIR="$CONFIG_DIR" NOTIFIER_BLOCK="$NOTIFIER_BLOCK" python3 - <<'PYCONFIG'
import os
import re
from pathlib import Path

config = Path(os.environ["CONFIG_DIR"])
notifier_block = os.environ["NOTIFIER_BLOCK"].lstrip("\n")
my_cfg = config / "my-printer.cfg"
printer_cfg = config / "printer.cfg"

def read_lines(path):
    return path.read_text(encoding="utf-8").splitlines(keepends=True) if path.exists() else []

def is_include(line, name):
    return bool(re.match(
        rf"^\s*\[include\s+{re.escape(name)}\]\s*(?:[#;].*)?$",
        line.rstrip("\r\n"),
    ))

def strip_oc_notifier_block(lines_list):
    out = []
    skipping = False
    pending_header_comment = None

    for line in lines_list:
        stripped = line.strip()

        if not skipping and re.match(r"^#\s*OpenCreator Notifier\b", stripped):
            pending_header_comment = line
            continue

        if re.match(r"^\[oc_notifier\]\s*(?:[#;].*)?$", stripped):
            skipping = True
            pending_header_comment = None
            continue

        if skipping:
            if re.match(r"^\[[^\]/]+\]\s*(?:[#;].*)?$", stripped):
                skipping = False
                out.append(line)
            continue

        if pending_header_comment is not None:
            out.append(pending_header_comment)
            pending_header_comment = None

        out.append(line)

    if pending_header_comment is not None:
        out.append(pending_header_comment)

    cleaned = []
    blank_run = 0
    for line in out:
        if line.strip() == "":
            blank_run += 1
            if blank_run <= 2:
                cleaned.append(line)
        else:
            blank_run = 0
            cleaned.append(line)

    return cleaned

# Remove [include oc_notifier.cfg] only from .cfg files (excluding backup and .conflict).
for cfg_file in config.rglob("*.cfg"):
    rel_parts = cfg_file.relative_to(config).parts
    if "backup" in rel_parts or cfg_file.name.endswith(".conflict"):
        continue
    orig_lines = read_lines(cfg_file)
    filtered = [line for line in orig_lines if not is_include(line, "oc_notifier.cfg")]
    if filtered != orig_lines:
        cfg_file.write_text("".join(filtered), encoding="utf-8")
        print(f"Removed [include oc_notifier.cfg] from {cfg_file}")

# Strip any existing [oc_notifier] block in my-printer.cfg and append a clean one.
existing_my_lines = read_lines(my_cfg)
stripped_lines = strip_oc_notifier_block(existing_my_lines)
base_text = "".join(stripped_lines).rstrip("\r\n")

if base_text:
    final_text = f"{base_text}\n\n{notifier_block.rstrip()}\n"
else:
    final_text = f"{notifier_block.rstrip()}\n"

my_cfg.write_text(final_text, encoding="utf-8")
print(f"Recreated [oc_notifier] block in {my_cfg}")

# Ensure exactly one shared include immediately before SAVE_CONFIG.
lines = read_lines(printer_cfg)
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

# Verify core integration files/sections.
grep -Eq '^[[:space:]]*\[oc_notifier\][[:space:]]*$' "$MY_PRINTER_CFG" \
    || die "Notifier Klipper section verification in my-printer.cfg failed"
grep -Eq "^[[:space:]]*backend_url:[[:space:]]*${BACKEND_URL//./\\.}[[:space:]]*$" "$MY_PRINTER_CFG" \
    || die "backend_url verification in my-printer.cfg failed"
grep -Eq '^[[:space:]]*remote_mode:[[:space:]]*True[[:space:]]*$' "$MY_PRINTER_CFG" \
    || die "Remote mode verification in my-printer.cfg failed"
grep -Eq '^[[:space:]]*\[include[[:space:]]+my-printer\.cfg[[:space:]]*\]' "$PRINTER_CFG" \
    || die "printer.cfg shared include verification failed"
[[ -s "$KLIPPY_EXTRAS/oc_notifier.py" && -s "$CONFIG_DIR/oc_notifier/relay.json" ]] \
    || die "Installed module or relay token file is missing"

say "Installation completed."
say "Backup: ${BACKUP_DIR}"
say "Klipper config: ${MY_PRINTER_CFG}"
say "Notifier module: ${KLIPPY_EXTRAS}/oc_notifier.py"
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