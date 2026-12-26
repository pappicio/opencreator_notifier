# Plugin notifications API

Any plugin can send a notification to the services configured in OpenCreator Notifier (0.8.0+).

    curl -H 'Content-Type: application/json' \
      -d '{"source": "my-plugin", "message": "Text", "photo": true, "macro": "PAUSE"}' \
      http://127.0.0.1:8888/api/plugin-event

- `source`: plugin id (letters, digits, `_`, `-`, max 64)
- `message`: the text (max 1000 characters)
- `photo`: `true` attaches a camera snapshot (default `false`)
- `macro`: optional, run first: `PAUSE`, `CANCEL_PRINT`, any macro. Passed as it is to the
  Moonraker in use; if it does not exist, the message is sent anyway

That is all a plugin needs. The call is **the same on the Creator and on the SBC**, in SoC and in
tunneled mode: on the SBC the notifier's Klipper module listens on the same local address and
forwards to the Creator (or [oc-tunneled-notifier](https://github.com/pappicio/oc-tunneled-notifier), if it is there). No token, no Moonraker address.

## Optional fields

| Field | |
|---|---|
| `title` | max 80 characters, default = `source` |
| `image` | instead of `photo`: path of a JPEG/PNG on the Creator, in `/usr/data/opencreator` or `/tmp`, max 2 MB. Copied before the reply |
| `image_base64` | instead of `photo`: JPEG/PNG in base64, max 2 MB (works from the SBC too) |

## Who can call

The Creator itself, the SBC (`remote_host` in `api-server.json`) and the `trusted_clients` of the
Moonraker in use, read by the notifier every 60 seconds (with `force_logins` only the first two).

**Whoever Moonraker trusts can send notifications and run macros from here too.** If you open
`trusted_clients` to everybody, that is your choice.

The user can switch off all plugins, or a single one, in the web page. New plugins start enabled.

## Reply

| HTTP | |
|---|---|
| 200 `{"ok": true, "accepted": true, "image": true}` | queued. A bad image does not stop the message: see `image_error` |
| 200 `{"ok": true, "accepted": false, "reason": "..."}` | not sent: `disabled`, `no_services` or `service_off` |
| 400 | wrong data (see `error`) |
| 403 | client not trusted |
| 503 | on the SBC: Creator not reachable |
| 429 | more than 6 notifications per minute from this plugin, or queue full |

Treat anything else (connection refused, 401 from versions before 0.8.0) as "notifier not available" and go on.

Ready to copy: `examples/oc_notify.sh`, `examples/oc_notify.py`, `examples/oc_notify.c`.
