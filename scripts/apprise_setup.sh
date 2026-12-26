#!/bin/sh
# Apprise: on this machine, or on another one on the network (external server). Run by install.sh and update.sh; by hand:
#   sh scripts/apprise_setup.sh            asks
#   sh scripts/apprise_setup.sh local      installs Apprise here
#   sh scripts/apprise_setup.sh ADDRESS    uses that server (192.168.1.50 = http://192.168.1.50:8000)
#   sh scripts/apprise_setup.sh --ask FILE only asks and writes the answer there (install.sh: before everything else)
#   sh scripts/apprise_setup.sh --update   asks nothing, keeps what was chosen
set -eu
PLUGIN_DIR="$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)"
# shellcheck source=/dev/null
. "$PLUGIN_DIR/scripts/env.sh"
H="$PLUGIN_DIR/app/apprise_choice.py"
CONFIG="$DATA_DIR/config.json"

choice() { "$BASE_PYTHON" -I "$H" "$@"; }
if ( : < /dev/tty > /dev/tty ) 2>/dev/null; then TTY=1; else TTY=0; fi
# oc-plugin shows the output of the scripts only at the end: what must be seen now goes to the terminal
say() { if [ "$TTY" = 1 ]; then printf '%s\n' "$*" > /dev/tty; fi; printf '%s\n' "$*"; }
ask() {
    printf '%s [%s]: ' "$1" "$2" > /dev/tty
    ANSWER=""; read -r ANSWER < /dev/tty || ANSWER=""
    [ -n "$ANSWER" ] || ANSWER="$2"
}

CURRENT="$(choice get "$CONFIG")"      # "local", an address, or empty: never chosen
WANT="${1:-${OC_APPRISE:-}}"
ASKED="${OC_APPRISE_ASKED:-0}"
ONLY_ASK=""
case "$WANT" in
    --update) WANT="${CURRENT:-local}" ;;
    --ask) ONLY_ASK="${2:?}"; WANT="${OC_APPRISE:-}" ;;
esac
if [ -z "$WANT" ]; then
    if [ "$TTY" = 1 ]; then
        ASKED=1
        case "$CURRENT" in http*) DEF=2 ;; *) DEF=1 ;; esac
        say ""
        say "===== Apprise (it delivers the notifications) ====="
        if [ "$SMALL" = 1 ]; then
            say "This printer has 256 MB of memory: Apprise has to run on another machine of your network"
            say "(SBC, Raspberry, PC, NAS...), nothing is installed here."
            say "In tunneled mode it is better to install the notifier on the SBC instead (Ctrl+C here), with:"
            say "  oc-plugin install $SBC_PLUGIN"
            ANSWER=2
        else
            say "  1) on this machine"
            say "  2) on another machine of your network: SBC, Raspberry, PC, NAS..."
            ask "Choice" "$DEF"
        fi
        case "$ANSWER" in
            2) case "$CURRENT" in http*) D="$CURRENT" ;; *) D=opencreatorsbc.local ;; esac
               ask "Address of that machine (IP, or IP:port)" "$D"; WANT="$ANSWER" ;;
            1) WANT=local ;;
            *) say "ERROR: 1 or 2."; exit 1 ;;
        esac
        [ -n "$WANT" ] || { say "ERROR: no address given."; exit 1; }
    else
        WANT="${CURRENT:-local}"
    fi
fi
if [ -n "$ONLY_ASK" ]; then
    [ "$WANT" = local ] || choice normalize "$WANT" > /dev/null || { say "ERROR: address not valid: $WANT (example: 192.168.1.50)"; exit 1; }
    printf '%s\n%s\n' "$WANT" "$ASKED" > "$ONLY_ASK"
    exit 0
fi

if [ "$WANT" != local ]; then
    URL="$(choice normalize "$WANT")" || { say "ERROR: address not valid: $WANT (example: 192.168.1.50)"; exit 1; }
    if ! choice probe "$URL" && [ "$ASKED" = 1 ]; then
        say "No Apprise server answers at $URL."
        ask "Install it there now, over SSH?" Y
        case "$ANSWER" in
            y|Y|yes|YES|Yes)
                HOST="$(choice host "$URL")"; PORT="$(choice port "$URL")"
                IP="$(choice ip "$HOST")" || { say "WARNING: $HOST not found on the network."; IP=""; }
                if [ -n "$IP" ]; then
                    ask "SSH user name on $HOST" pi; U="$ANSWER"
                    ask "SSH port" 22; P="$ANSWER"
                    case "$U" in ''|-*|*[!A-Za-z0-9._-]*) say "ERROR: user name not valid."; exit 1 ;; esac
                    case "$P" in ''|*[!0-9]*) say "ERROR: SSH port not valid."; exit 1 ;; esac
                    command -v ssh >/dev/null 2>&1 || { say "ERROR: ssh client missing."; exit 1; }
                    B64="$(choice payload "$PLUGIN_DIR")"
                    say "Connecting to $U@$IP:$P. The password goes to ssh only and is not stored."
                    ssh -tt -p "$P" -l "$U" "$IP" "sh -c 'D=\$(mktemp -d) && echo $B64 | base64 -d | tar xzf - -C \$D && OC_PORT=$PORT sh \$D/server/install.sh; R=\$?; rm -rf \$D; exit \$R'" \
                        < /dev/tty > /dev/tty 2>&1 || say "WARNING: Apprise server not installed there (see the messages above)."
                fi ;;
        esac
    fi
    if choice probe "$URL"; then say "[OK] Apprise server: $URL"
    else
        say "WARNING: no answer from $URL. It stays configured: notifications start when that machine answers."
        say "  To install the server there:  curl -fsSL https://raw.githubusercontent.com/pappicio/opencreator_notifier/main/server/install.sh | sh"
    fi
    choice set "$CONFIG" "$URL"
    echo "Apprise is not installed on this machine: $URL is used."
    exit 0
fi

if [ "$SMALL" = 1 ] && [ "${1:-}" != --update ]; then
    say "ERROR: this printer has 256 MB of memory, Apprise is not installed here. Give the address of another machine:"
    say "  OC_APPRISE=192.168.1.50 oc-plugin install https://github.com/pappicio/opencreator_notifier"
    exit 1
fi

# ---- Apprise on this machine -----------------------------------------------------------------------------------
if [ -L "$VENV" ]; then
    echo "ERROR: Virtual environment path must not be a symlink: $VENV" >&2
    exit 1
fi
if "$VENV/bin/python" -c "import apprise; assert apprise.__version__ == '$APPRISE_VERSION'" >/dev/null 2>&1; then
    echo "Apprise $APPRISE_VERSION is already installed."
else
    if [ -x "$VENV/bin/python" ] && "$VENV/bin/python" -c "import sys" >/dev/null 2>&1; then
        echo "Existing Python environment found: $VENV"
    elif [ -e "$VENV" ]; then
        echo "ERROR: Invalid environment path already exists: $VENV" >&2
        echo "It was left untouched. Inspect it before retrying." >&2
        exit 1
    else
        say "Creating the Python environment..."
        "$BASE_PYTHON" -m venv "$VENV"
    fi
    "$VENV/bin/python" -m ensurepip --upgrade
    say "Downloading and installing Apprise $APPRISE_VERSION: a minute or more..."
    # PyYAML has no ready package for MIPS: pip would build it here, with Cython, and can run out of
    # memory. wheels/ has it in pure Python. Nothing is ever compiled here.
    "$VENV/bin/python" -m pip install --only-binary :all: --find-links "$PLUGIN_DIR/wheels" "apprise==$APPRISE_VERSION" || {
        echo "ERROR: Apprise could not be installed on this machine." >&2
        echo "It can run on another one: install again and choose 2 (another machine of your network)." >&2
        exit 1
    }
fi
"$VENV/bin/python" -c "import apprise, requests; assert apprise.__version__ == '$APPRISE_VERSION'"
if [ -n "$CURRENT" ] || [ "$ASKED" = 1 ] || [ "${1:-}" = local ]; then choice set "$CONFIG" local; fi
say "[OK] Apprise $APPRISE_VERSION: on this machine."
