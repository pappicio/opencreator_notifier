#!/usr/bin/env bash
# OpenCreator Notifier - SBC side of the tunneled integration.
# Sent over SSH by scripts/install_sbc.sh (runs on the external Klipper host).
# Needs OC_MODULE_B64 (klippy module, base64) and OC_TOKEN (relay token).
set -Eeuo pipefail

say() { printf '[SBC] %s\n' "$*"; }
die() { printf '[SBC] ERROR: %s\n' "$*" >&2; exit 1; }
[[ -n "${OC_MODULE_B64:-}" && -n "${OC_TOKEN:-}" ]] || die "Missing payload"
[[ "$OC_TOKEN" =~ ^[A-Za-z0-9_-]{32,}$ ]] || die "Invalid relay token format"
command -v python3 >/dev/null || die "python3 not found"
for d in "${HOME}/printer_data/plugins" "${HOME}/opencreator-plugins"; do
    if [[ -d "$d/oc-tunneled-notifier" || -d "$d/opencreator_notifier" ]]; then
        say "The notifier is installed on this SBC as a plugin: nothing to configure."
        exit 0
    fi
done

CONFIG_DIR="${HOME}/printer_data/config"
PRINTER_CFG="${CONFIG_DIR}/printer.cfg"
MY_PRINTER_CFG="${CONFIG_DIR}/my-printer.cfg"
STANDALONE_CFG="${CONFIG_DIR}/oc_notifier.cfg"
KLIPPY_PLUGINS="${HOME}/klipper/klippy/plugins"
KLIPPY_EXTRAS="${HOME}/klipper/klippy/extras"
[[ -d "$CONFIG_DIR" ]] || die "Klipper config directory not found: $CONFIG_DIR"
[[ -f "$PRINTER_CFG" ]] || die "printer.cfg not found: $PRINTER_CFG"
mkdir -p "$KLIPPY_PLUGINS"
umask 077

STAMP="$(date +%Y%m%d-%H%M%S)"
BACKUP_DIR="${CONFIG_DIR}/backup/oc-notifier-tunneled-${STAMP}"
mkdir -p "$BACKUP_DIR" "${CONFIG_DIR}/oc_notifier" "${CONFIG_DIR}/notifier"
for f in "$PRINTER_CFG" "$MY_PRINTER_CFG" "${KLIPPY_PLUGINS}/oc_notifier.py" "${KLIPPY_EXTRAS}/oc_notifier.py" "${CONFIG_DIR}/oc_notifier/relay.json"; do
    [[ -e "$f" ]] && cp -a "$f" "$BACKUP_DIR/"
done

NEW_MODULE="$(mktemp)"; trap 'rm -f "$NEW_MODULE"' EXIT
printf '%s' "$OC_MODULE_B64" | base64 -d > "$NEW_MODULE"
[[ -s "$NEW_MODULE" ]] || die "Empty module"
rm -f "$STANDALONE_CFG" "${KLIPPY_EXTRAS}/oc_notifier.py"
cp "$NEW_MODULE" "${KLIPPY_PLUGINS}/oc_notifier.py"

OLD_TOKEN="$(python3 - "${CONFIG_DIR}/oc_notifier/relay.json" <<'PY' 2>/dev/null || true
import json, sys
print(json.load(open(sys.argv[1]))["opencreator_notifier"]["_relay_token"])
PY
)"
python3 - "${CONFIG_DIR}/oc_notifier/relay.json" "$OC_TOKEN" <<'PY'
import json, os, sys
path, token = sys.argv[1:3]
tmp = path + ".tmp"
with open(tmp, "w", encoding="utf-8") as f:
    json.dump({"opencreator_notifier": {"_relay_token": token}}, f)
    f.write("\n")
os.replace(tmp, path)
PY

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
[[ -s "${KLIPPY_PLUGINS}/oc_notifier.py" && -s "${CONFIG_DIR}/oc_notifier/relay.json" ]] || die "Missing installed files"
say "Installed ${KLIPPY_PLUGINS}/oc_notifier.py (backup: ${BACKUP_DIR})"

# Klipper must restart to load the module, but never during a print.
STATE="$(python3 - <<'PY' 2>/dev/null || echo unknown
import json, urllib.request
r = urllib.request.urlopen("http://127.0.0.1:7125/printer/objects/query?print_stats", timeout=4)
print(json.load(r)["result"]["status"]["print_stats"]["state"])
PY
)"
if [[ "$STATE" == "printing" || "$STATE" == "paused" ]]; then
    say "Print in progress: restart Klipper after it ends to load the notifier."
elif sudo -n systemctl restart klipper 2>/dev/null; then
    say "Klipper restarted."
else
    say "Restart Klipper to load the notifier (sudo not available without password)."
fi
