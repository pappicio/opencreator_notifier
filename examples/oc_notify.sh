#!/bin/sh
# Usage: oc_notify.sh <plugin-id> <message> [true|false: photo] [macro]
# Same call on the Creator and on the SBC. Never fails the caller.
esc() { printf '%s' "$1" | tr '\r\n\t' '   ' | sed 's/\\/\\\\/g; s/"/\\"/g'; }
[ "${3:-}" = true ] && PHOTO=true || PHOTO=false
curl -s -m 12 -H 'Content-Type: application/json' \
    --data-binary "{\"source\":\"$(esc "$1")\",\"message\":\"$(esc "$2")\",\"photo\":$PHOTO,\"macro\":\"$(esc "${4:-}")\"}" \
    http://127.0.0.1:8888/api/plugin-event || true
