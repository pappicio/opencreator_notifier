#!/usr/bin/env bash
set -Eeuo pipefail

# OpenCreator Notifier - Tunneled Klipper integration
# Run this installer on the remote Klipper host.

PLUGIN_DIR="/usr/data/opencreator/plugins/opencreator_notifier"
REMOTE_MODULE="${PLUGIN_DIR}/klippy/oc_notifier.py"
REMOTE_SECRETS="/usr/data/opencreator/opencreator_notifier_data/moonraker.secrets"

say() { printf '\n%s\n' "$*"; }
die() { printf '\nERROR: %s\n' "$*" >&2; exit 1; }
need() { command -v "$1" >/dev/null 2>&1 || die "Required command not found: $1"; }

for cmd in ssh python3 grep cp mkdir rm; do need "$cmd"; done

say "OpenCreator Notifier - Tunneled Integration"

CONFIG_DIR="${HOME}/printer_data/config"
PRINTER_CFG="${CONFIG_DIR}/printer.cfg"
MY_PRINTER_CFG="${CONFIG_DIR}/my-printer.cfg"
STANDALONE_CFG="${CONFIG_DIR}/oc_notifier.cfg"
MODE_MONITOR_CONFIG="${CONFIG_DIR}/config.json"

[[ -d "$CONFIG_DIR" ]] || die "Klipper config directory not found: $CONFIG_DIR"
[[ -f "$PRINTER_CFG" ]] || die "printer.cfg not found: $PRINTER_CFG"

KLIPPY_PLUGINS="${HOME}/klipper/klippy/plugins"
KLIPPY_EXTRAS="${HOME}/klipper/klippy/extras"
mkdir -p "$KLIPPY_PLUGINS"

resolve_ipv4_fast() {
    local host="$1"
    if [[ "$host" =~ ^([0-9]{1,3}\.){3}[0-9]{1,3}$ ]]; then
        printf '%s' "$host"
        return 0
    fi
    timeout 2 python3 - "$host" <<'PY' 2>/dev/null || true
import socket, sys
try:
    socket.setdefaulttimeout(1.5)
    infos = socket.getaddrinfo(sys.argv[1], None, socket.AF_INET, socket.SOCK_STREAM)
    if infos:
        print(infos[0][4][0])
except Exception:
    pass
PY
}

CREATOR_IP=""
if [[ -f "$MODE_MONITOR_CONFIG" ]]; then
    CREATOR_IP="$(python3 - "$MODE_MONITOR_CONFIG" <<'PY'
import json, sys
try:
    with open(sys.argv[1], encoding="utf-8") as f:
        data = json.load(f)
    val = data.get("creator_ip", "")
    if isinstance(val, str):
        print(val.strip())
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
if not re.fullmatch(r"[A-Za-z0-9.-]+", value):
    raise SystemExit("Invalid Creator 5 name or IP")
data = {}
if os.path.exists(path):
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
if not isinstance(data, dict):
    raise SystemExit("config.json is not a JSON object")
data["creator_ip"] = value
os.makedirs(os.path.dirname(path), exist_ok=True)
tmp = path + ".tmp"
with open(tmp, "w", encoding="utf-8") as f:
    json.dump(data, f, indent=2)
    f.write("\n")
os.replace(tmp, path)
PY
fi

RESOLVED_IP="$(resolve_ipv4_fast "$CREATOR_IP")"
if [[ -n "$RESOLVED_IP" ]]; then
    say "Resolved ${CREATOR_IP} -> ${RESOLVED_IP}"
    read -r -p "Creator 5 IP [${RESOLVED_IP}]: " SSH_HOST
    SSH_HOST="${SSH_HOST:-$RESOLVED_IP}"
else
    say "Could not quickly resolve ${CREATOR_IP}; using host directly."
    read -r -p "Creator 5 IP or host [${CREATOR_IP}]: " SSH_HOST
    SSH_HOST="${SSH_HOST:-$CREATOR_IP}"
fi

read -r -p "Creator 5 SSH username [opencreator]: " SSH_USER
SSH_USER="${SSH_USER:-opencreator}"
read -r -p "Creator 5 SSH port [22]: " SSH_PORT
SSH_PORT="${SSH_PORT:-22}"
[[ "$SSH_PORT" =~ ^[0-9]+$ ]] || die "Invalid SSH port"

WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT
umask 077

REMOTE_EXPORT_CMD="/usr/data/python-hf/bin/python3 -c 'import base64,json; m=open(\"$REMOTE_MODULE\",\"rb\").read(); s=json.load(open(\"$REMOTE_SECRETS\")); print(json.dumps({\"module\":base64.b64encode(m).decode(\"ascii\"),\"token\":s[\"opencreator_notifier\"][\"_relay_token\"]}))'"
ssh -p "$SSH_PORT" -o ConnectTimeout=5 -o ServerAliveInterval=5 "${SSH_USER}@${SSH_HOST}" "$REMOTE_EXPORT_CMD" > "$WORK_DIR/export.json" \
    || die "SSH export failed."

python3 - "$WORK_DIR/export.json" "$WORK_DIR/oc_notifier.py" "$WORK_DIR/relay-token" <<'PY'
import base64, json, pathlib, sys
src, mod_out, tok_out = sys.argv[1:4]
data = json.load(open(src, encoding="utf-8"))
mod = base64.b64decode(data["module"], validate=True)
tok = data["token"]
if not mod or not isinstance(tok, str) or len(tok) < 32:
    raise SystemExit("Invalid export data")
pathlib.Path(mod_out).write_bytes(mod)
pathlib.Path(tok_out).write_text(tok, encoding="ascii")
PY

TOKEN="$(cat "$WORK_DIR/relay-token")"
[[ "$TOKEN" =~ ^[A-Za-z0-9_-]{32,}$ ]] || die "Invalid relay token format"

STAMP="$(date +%Y%m%d-%H%M%S)"
BACKUP_DIR="${CONFIG_DIR}/backup/oc-notifier-tunneled-${STAMP}"
mkdir -p "$BACKUP_DIR" "${CONFIG_DIR}/oc_notifier" "${CONFIG_DIR}/notifier"

for f in "$PRINTER_CFG" "$MY_PRINTER_CFG" "${KLIPPY_PLUGINS}/oc_notifier.py" "${KLIPPY_EXTRAS}/oc_notifier.py" "${CONFIG_DIR}/oc_notifier/relay.json"; do
    [[ -e "$f" ]] && cp -a "$f" "$BACKUP_DIR/"
done

rm -f "$STANDALONE_CFG" "${KLIPPY_EXTRAS}/oc_notifier.py"
cp "$WORK_DIR/oc_notifier.py" "${KLIPPY_PLUGINS}/oc_notifier.py"

python3 - "${CONFIG_DIR}/oc_notifier/relay.json" "$TOKEN" <<'PY'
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
remote_mode: True

# Custom macros copied from the Creator 5 (SoC mode); optional include.
[include notifier/notifier.cf[g]]"

CONFIG_DIR="$CONFIG_DIR" NOTIFIER_BLOCK="$NOTIFIER_BLOCK" python3 - <<'PYCONFIG'
import os, re
from pathlib import Path

config = Path(os.environ["CONFIG_DIR"])
notifier_block = os.environ["NOTIFIER_BLOCK"].strip()
my_cfg = config / "my-printer.cfg"
printer_cfg = config / "printer.cfg"

DROP_KEYS = ("creator_host", "backend_url", "relay_token_file")

def read_lines(p):
    return p.read_text(encoding="utf-8").splitlines(keepends=True) if p.exists() else []

def is_include(line, name):
    return bool(re.match(rf"^\s*\[include\s+{re.escape(name)}\]\s*(?:[#;].*)?$", line.rstrip("\r\n")))

def strip_oc_notifier(lines_list):
    out = []
    in_oc = False
    for line in lines_list:
        s = line.strip()
        if re.match(r"^#\s*(?:OpenCreator Notifier|Custom macros copied from the Creator 5)\b", s):
            continue
        if re.match(r"^\[oc_notifier\]\s*(?:[#;].*)?$", s):
            in_oc = True
            continue
        if re.match(r"^\[include\s+notifier/notifier\.cf\[g\]\]\s*(?:[#;].*)?$", s):
            continue
        if re.match(r"^(?:" + "|".join(DROP_KEYS) + r")\s*[:=]", s):
            continue
        if in_oc:
            if line[:1] in ("#", ";"):      # not ours: it belongs to what follows (e.g. "# BEGIN oc-wled")
                out.append(line)
                continue
            if s == "" or re.match(r"^remote_mode\s*[:=]\s*True\b", s, re.IGNORECASE):
                continue
            if re.match(r"^\[[^\]]+\]\s*(?:[#;].*)?$", s):
                in_oc = False
                out.append(line)
            continue
        out.append(line)

    cleaned, blanks = [], 0
    for line in out:
        if line.strip() == "":
            blanks += 1
            if blanks <= 1:
                cleaned.append(line)
        else:
            blanks = 0
            cleaned.append(line)
    return cleaned

for cfg_file in config.rglob("*.cfg"):
    parts = cfg_file.relative_to(config).parts
    if "backup" in parts or cfg_file.name.endswith(".conflict"):
        continue
    orig = read_lines(cfg_file)
    filt = [l for l in orig if not is_include(l, "oc_notifier.cfg")]
    if filt != orig:
        cfg_file.write_text("".join(filt), encoding="utf-8")

base = "".join(strip_oc_notifier(read_lines(my_cfg))).strip("\r\n")
final_my = f"{base}\n\n{notifier_block}\n" if base else f"{notifier_block}\n"
my_cfg.write_text(final_my, encoding="utf-8")

p_lines = read_lines(printer_cfg)
inc = "[include my-printer.cfg]\n"
p_upd = [l for l in p_lines if not is_include(l, "my-printer.cfg")]
save_idx = next((i for i, l in enumerate(p_upd) if "SAVE_CONFIG" in l), None)
if save_idx is None:
    if p_upd and p_upd[-1].strip():
        p_upd.append("\n")
    p_upd.append(inc)
else:
    p_upd.insert(save_idx, inc)
printer_cfg.write_text("".join(p_upd), encoding="utf-8")
PYCONFIG

grep -Eq '^[[:space:]]*\[oc_notifier\][[:space:]]*$' "$MY_PRINTER_CFG" || die "Missing [oc_notifier]"
grep -Eq '^[[:space:]]*remote_mode:[[:space:]]*True[[:space:]]*$' "$MY_PRINTER_CFG" || die "Missing remote_mode: True"
! grep -Eq '^[[:space:]]*(creator_host|backend_url|relay_token_file)[[:space:]]*[:=]' "$MY_PRINTER_CFG" || die "Unwanted keys left in my-printer.cfg"
[[ -s "${KLIPPY_PLUGINS}/oc_notifier.py" && -s "${CONFIG_DIR}/oc_notifier/relay.json" ]] || die "Missing installed files"

say "Completed. Module installed in ${KLIPPY_PLUGINS}/oc_notifier.py (backup: ${BACKUP_DIR})"

read -r -p "Restart Klipper now? [Y/n]: " ans
if [[ -z "$ans" || "$ans" =~ ^[Yy]$ ]]; then
    sudo systemctl daemon-reload
    sudo systemctl restart klipper
    say "Klipper restarted."
fi
