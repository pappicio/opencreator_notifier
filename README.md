# OpenCreator Notifier

OpenCreator Notifier is a plugin for OpenCreator / Flashforge Creator 5 that provides printer event monitoring and configurable macro notifications through [Apprise](https://github.com/caronc/apprise).

> **Disclaimer**
>
> This plugin is provided "as is", without warranty of any kind, express or implied. Whoever installs or uses it does so entirely at
> their own risk and under their own full responsibility. To the maximum extent permitted by law, the author accepts no
> liability of any kind for any damage, loss or injury, direct or indirect, to the printer, to prints, to property, to data or
> to people, arising from installing it, using it or not being able to use it. By installing it you accept these terms.

The plugin integrates with Moonraker and Klipper while keeping its application, configuration, data, logs, and Python environment inside its own plugin directory.

---

## Where it runs

| Where | Plugin |
|---|---|
| **Creator 5** (this one, native C) | `oc-plugin install https://github.com/pappicio/opencreator_notifier` |
| **SBC**, in tunneled mode (Python) | `oc-plugin install https://github.com/pappicio/oc-tunneled-notifier` |

**Only one of the two is installed**, and this installer asks:

| Printer | With an SBC | Without |
|---|---|---|
| **512 MB** | asks: here or on the SBC | installs here |
| **256 MB** | goes on the SBC, after a yes | not installed: it says why |

Both work in SoC and in tunneled mode. With the one of the SBC nothing runs on the printer, but the SBC has to stay on. If
the SBC already has it, this installer says so and stops. Updates never ask and never stop.
[OC Spaghetti](https://github.com/pappicio/oc-spaghetti) 0.4.0 or later finds the notifier by itself, wherever it is.

The installer asks where **Apprise** (the program that delivers the notifications) runs:

1. **on this machine**: installed in its own Python environment, as always. Only on printers with 512 MB of memory;
2. **on another machine of your network**, by IP address (SBC, Raspberry, PC, NAS...): nothing is installed here, no Python
   environment. The only choice on a printer with 256 MB that already has this plugin.

Updates ask nothing and keep the choice. To change it: `sh scripts/apprise_setup.sh` in the plugin folder, then
`oc-plugin restart opencreator_notifier`; the address alone can also be changed in the web page (**Apprise server**).

### The Apprise server

If the machine you choose has none, the installer offers to install it there over SSH. By hand, on that machine (Linux
with systemd, as your normal user):

    curl -fsSL https://raw.githubusercontent.com/pappicio/opencreator_notifier/main/server/install.sh | sh

It listens on port 8000 (`OC_PORT` to change it), only for addresses of the local network, and starts Apprise only while a
notification is sent. Remove it with `sh ~/oc-apprise-server/install.sh remove`. The official
[Apprise API](https://github.com/caronc/apprise-api) works too, for example in Docker:

    docker run -d --name apprise --restart unless-stopped -p 8000:8000 caronc/apprise

Only `http://` on your own network: the addresses and tokens of your services travel to that machine for every
notification. Do not open it to the internet.

## Native core (v0.7)

The resident service is now a native C binary (`scripts/oc-notifier`): web UI, SSH login,
Moonraker monitor, macro handling and config. Python + Apprise are started **only while a
notification is being sent** (`app/oc_sender.py`) and exit right after; provider
definitions/validation use `app/oc_providers.py` the same way.

Build (on the Ubuntu VM with the Creator 5 toolchain), it writes `scripts/oc-notifier`:

    make CROSS_COMPILE=/path/to/mips-xburst2-linux-gnu-

If the toolchain has no static `libcrypt.a`, use `make STATIC=0 ...`. `sh build.sh` does it with Zig instead
(`pip install ziglang==0.17.1`): it works, but the service then uses more memory.

Limits: webcam snapshot URLs must be `http://` (no TLS in the native core).

## Features

- Notifications through Apprise: Bark, Discord, Email (SMTP), Google Chat, Gotify, Home Assistant, Matrix, Mattermost, Microsoft Teams, ntfy, Prowl, Pushover, Pushsafer, Slack and Telegram (15 providers).
- Printer event notifications.
- Configurable notification preferences.
- Monitoring of existing Klipper macros.
- Plugin-managed custom macros.
- Per-macro notification preferences.
- Optional screenshot attachments for macro notifications.
- Support for duplicate macro definitions without duplicating notification settings.
- Background notification processing to avoid blocking macro execution.
- Dedicated Python virtual environment.
- Plugin-managed Moonraker secrets integration.
- English, French and Italian interface; other languages can be added, see [Languages](#languages).

---

## Languages

A language is one file, `web/languages/<code>.json`, and the page lists all the ones it finds. To add one:

1. Download English from the page, translate the texts, set `code` (`de`, `pt-BR`), `name` and `native_name`. What is between `{ }` stays as it is.
2. Upload it from the page (it is kept in the data folder, updates do not touch it), or put it in `web/languages/` to have it in the plugin.

Texts that are missing are shown in English.

---

## Notifications

OpenCreator Notifier uses **Apprise** as its notification backend.

Apprise provides a unified notification interface with support for a wide range of notification services.

**Currently integrated notification providers:**

- Bark
- Discord
- Email (SMTP)
- Google Chat
- Gotify
- Home Assistant
- Matrix
- Mattermost
- Microsoft Teams
- ntfy
- Prowl
- Pushover
- Pushsafer
- Slack
- Telegram

Additional notification providers will be added over time, continuously expanding the range of supported services.

The notification system is configured through the plugin's web interface.

Notification preferences allow users to select which printer events should trigger notifications and configure the available options for each notification provider.

Depending on the number of configured providers, notification frequency and service usage, the notification system may increase overall system resource consumption.


---

## On the touchscreen

With [HappyScreen](https://opencreatorcfw.github.io/happyscreen/) 0.8.0 or newer the printer's touchscreen can have a **Notifier**
page. Turn on **Add to HappyScreen** in the web page and tick what you want there; it is saved at once. It is off until you want it.
On the screen: **Settings**, **HappyPlugins**, or hold a widget on the home screen and add **Notifier**.

- It can switch all the notifications on and off, or only one service, one event or the other plugins; send a test and a picture of
  now, and it says if a service refused it.
- **There is no login on the touchscreen**: who can touch it, or use the Moonraker of the printer, can use what you ticked. It shows
  only the names of the services, never addresses or tokens.
- The choice is kept on the printer, so it is the same for this plugin and for oc-tunneled-notifier.
- The page talks with this plugin through Moonraker, never through Klipper, and only while it is open. The API Server of the printer
  (1.25.0 or newer) puts it there and takes it away.

## Macro Notifications

The plugin provides separate management pages for existing macros and custom macros.

### Existing Macros

Existing macros are discovered from the Klipper configuration files reachable through the printer configuration.

The plugin:

- Scans available macro definitions.
- Allows the user to select which macros are monitored.
- Allows notification preferences to be configured individually.
- Supports optional screenshot attachments.
- Groups definitions with the same macro name into a single entry.
- Displays the configuration files and locations where duplicate definitions were found.

Duplicate definitions of the same macro name share a single notification preference.

The plugin does not modify existing macro definitions in order to add notifications.

### Custom Macros

Custom macros are managed by OpenCreator Notifier and stored in the plugin-managed macro configuration.

Users can:

- Create custom macros.
- Edit existing custom macros.
- Delete custom macros.
- Enable or disable monitoring.
- Enable or disable notifications.
- Configure optional screenshot attachments.
- View the macro configuration.

Custom macro definitions are managed separately from the printer's existing macros.

The plugin checks macro names to avoid conflicts with existing macros and duplicate custom macro names.

---

## Plugin Notifications

Any other plugin can send its own notifications through OpenCreator Notifier: a text, an optional
photo and an optional macro. One HTTP call, no token, nothing to configure. The call is the same
on the Creator and on the SBC, in SoC and in Tunneled mode.

### Send one

```sh
curl -m 12 -H 'Content-Type: application/json' \
  -d '{"source": "my-plugin", "title": "Filament", "message": "Spool almost empty", "photo": true, "macro": "PAUSE"}' \
  http://127.0.0.1:8888/api/plugin-event
```

| Field | Required | |
|---|---|---|
| `source` | yes | id of your plugin: letters, digits, `_`, `-`, max 64 |
| `message` | yes | the text, max 1000 characters (`\n` for a new line) |
| `title` | no | max 80 characters, default: `source` |
| `photo` | no | `true` attaches a camera snapshot |
| `image` | no | your own JPEG/PNG instead of the camera: a path on the Creator, max 2 MB |
| `image_base64` | no | the same, as base64: works from the SBC too |
| `macro` | no | Klipper macro to run, sent before the message |

The answer is `{"ok": true, "accepted": true, ...}` when the notification is queued. With
`"accepted": false`, `reason` says why: `disabled` (switched off by the user), `no_services`
or `service_off`.

### Add it to your plugin

1. Copy the function for your language from `examples/`: `oc_notify.sh`, `oc_notify.py` or `oc_notify.c`.
2. Call it when something happens, always with your plugin id as `source`:

   ```sh
   sh oc_notify.sh my-plugin "Spool almost empty" true PAUSE
   ```

   ```python
   oc_notify("my-plugin", "Spool almost empty", photo=True, macro="PAUSE")
   ```

   ```c
   oc_notify("my-plugin", "Spool almost empty", 1, "PAUSE");
   ```

3. Do not make the notifier a requirement: if it is missing or switched off the functions just
   return, and your plugin goes on.
4. Notify when something changes, not in a loop: more than 6 notifications a minute are refused (429).

### In the web page

A plugin appears under Plugin Notifications by itself at its first notification, enabled. Each one
has its own box, where it can be switched off or removed, with its last notification: time, title,
text, photo and macro.

- **Photo**: `yes`, `no`, or `requested, but not sent` (for example when the camera does not answer).
- **Macro**: `sent to Klipper` means that Moonraker accepted it. If the macro does not exist, Klipper
  only says so in its console.

The last notification is kept in memory only: it is empty again after a restart of the notifier.

Whoever Moonraker trusts (`trusted_clients`) can send notifications and run macros this way. All the
details are in [docs/PLUGIN_API.md](docs/PLUGIN_API.md).

---

## Screenshot Notifications

Macro notifications can optionally include a printer screenshot.

Screenshot attachment behavior depends on:

- The screenshot preference configured for the individual macro.
- The global screenshot/photo notification setting.
- Screenshot availability at the time the notification is generated.

If screenshots are disabled globally, macro notifications will not attach images even when an individual macro has screenshot notifications enabled.

---

## Non-blocking Notifications

Macro notifications are processed asynchronously.

When a monitored macro executes successfully, the Klipper component queues the notification event for background processing.

This prevents notification network requests from blocking the normal macro execution path.

Notifications are not generated when the monitored macro execution fails before returning successfully.

---

## Installation

OpenCreator plugins are managed through the OpenCreator Plugin Manager.

### Install from a local directory

If the plugin files are available locally:

    oc-plugin install https://github.com/pappicio/opencreator_notifier



The Plugin Manager handles plugin installation and synchronization of the declared Klipper component and configuration files.

### Installation preparation

The plugin installation script prepares the required directories and Python environment.

The installation process:

1. Creates plugin-owned data, log, and backup directories.
2. Removes links, includes and sections left by older versions (with backup).
3. Asks where Apprise runs. On this machine: creates the Python virtual environment, installs the required version when
   needed and verifies it. On another one: only checks that it answers.
4. Installs what is missing of API Server and Mode Monitor on the two machines, asking first.

---



### Tunneled Mode (external Klipper host)

Nothing extra to run, and nothing is installed on the SBC from here: no SSH. The macros run on the SBC are reported by a Klipper module that comes with its [Mode Monitor](https://github.com/pappicio/oc-tunneled-mode-monitor) 2.10.0 or later; the installer says if it has to be updated. The module that older versions of this plugin put there over SSH still works.

Notification provider credentials stay on the Creator 5; Apprise is not needed on the SBC.

---

## Python Environment

OpenCreator Notifier uses an isolated Python virtual environment located inside the plugin directory.

    opencreator_notifier/
    +-- apprise-venv/

The environment is created using the Creator 5 Python interpreter:

    /usr/data/python-hf/bin/python3

The plugin does not require the virtual environment to be manually activated.

Instead, the service uses the virtual environment's interpreter directly:

    apprise-venv/bin/python

This keeps the plugin's Python dependencies isolated from the system Python installation and other OpenCreator plugins.

### Apprise

The plugin currently installs:

    Apprise 2.3.0

Apprise is installed inside the plugin virtual environment together with its required dependencies.

The installation is version-pinned to avoid unexpected changes caused by upstream releases.

### Core dependencies

Apprise's core dependencies include:

- certifi
- requests
- urllib3
- requests-oauthlib
- click
- Markdown
- PyYAML

Additional packages required by these dependencies are installed automatically by pip.

The plugin does not install Apprise's optional development, testing, or all-plugin dependency groups.

---

## Configuration and Data

Plugin-owned configuration and runtime data are stored inside the plugin directory.

The plugin uses its own data directory for configuration and secrets-related data.

Klipper module and configuration are declared in `opencreator-plugin.json` and managed by `oc-plugin`. No manual includes or symbolic links are needed.

Custom macros are stored in `notifier/notifier.cfg`. They can be created, edited and deleted in the page, in SoC and in tunneled mode; each change is also copied at once to the SBC (`remote_host` in `api-server.json`) through its Moonraker API. Restart Klipper to load them. At the first copy, the ones that only the SBC has are taken here. The page lists the macros of the Klipper in use.

Sensitive information such as notification provider credentials should never be committed to the repository.

---

## Plugin Structure

The plugin directory contains the application, frontend, configuration, Klipper component, scripts, and runtime data.

```text
opencreator_notifier/
├── app/
│   ├── telegram_notify.py
│   ├── provider_manager.py
│   ├── macro_manager.py
│   └── providers/
│       ├── discord/
│       ├── email_smtp/
│       ├── google_chat/
│       ├── gotify/
│       ├── matrix/
│       ├── mattermost/
│       ├── msteams/
│       ├── ntfy/
│       ├── pushover/
│       ├── slack/
│       └── telegram/
│           └── provider.py
├── config/
│   └── oc_notifier.cfg
├── klippy/
│   └── oc_notifier.py
├── scripts/
│   ├── install.sh
│   ├── update.sh
│   ├── start.sh
│   └── uninstall.sh
├── web/
│   ├── index.html
│   ├── opencreator-logo.png
│   └── languages/
│       ├── en.json
│       ├── fr.json
│       └── it.json
├── data/
├── backup/
├── manifest.json
├── NOTICE
├── LICENSE
└── README.md
```

The provider implementations and their configuration interfaces are stored in their respective directories under `app/providers/`.

The exact contents may change between plugin releases.

## Updating

Updates are handled through the OpenCreator Plugin Manager.

The plugin's update preparation script reuses the installation logic to verify and prepare the Python environment.

If the correct Apprise version is already installed and working, the installation script does not reinstall it unnecessarily.

This helps avoid unnecessary downloads and reduces update time.

---

## Uninstallation

Uninstallation is handled by the OpenCreator Plugin Manager.

The plugin's uninstall script:

- Removes leftovers of older versions (includes, sections, links), with backup.
- Leaves unrelated files and links untouched.
- Removes the plugin's dedicated Python virtual environment.
- Preserves plugin configuration and data during the uninstall preparation step.

The Plugin Manager is responsible for removing plugin-managed Klipper synchronization links and completing plugin removal.

---

## Troubleshooting

### Plugin service does not start

Check the plugin status:

    oc-plugin status opencreator_notifier

Check the plugin logs:

    oc-plugin logs opencreator_notifier

Verify that the plugin's Python environment exists:

    ls -l apprise-venv/bin/python

### Apprise is missing

Run the plugin installation preparation script:

    sh scripts/install.sh

The script verifies the virtual environment and installs the pinned Apprise version when necessary.

### Notifications are not received

Verify:

- Notification provider configuration and credentials.
- The selected notification events.
- The plugin service status.
- Network connectivity.
- The configured macro notification preferences. 
- Whether screenshot notifications are enabled globally and for the selected macro.

### Macro notifications are not triggered

Verify that:

- The macro is listed in the macro management page.
- Monitoring is enabled for the macro.
- Notifications are enabled.
- Klipper has loaded the OpenCreator Notifier component.
- The macro completes successfully.

---

## Development and Safety

OpenCreator Notifier is designed to manage its own files and configuration.

Existing printer macro definitions are not rewritten to insert notification code.

Plugin installation, update, and removal are designed to operate on plugin-owned resources and to avoid replacing unrelated files.

Changes to the plugin should be tested on a compatible OpenCreator / Creator 5 installation before release.

---

## License

See the repository's license file for licensing information.

## What it installs or checks

The OpenCreator plugins work together, so installing or updating any of them checks that these are present on both
machines, and installs the missing ones:

| Machine | Plugin | What it is for |
|---|---|---|
| Creator 5 (SoC) | [api-server](https://github.com/pappicio/api-server) | dashboard of the Creator, SoC / tunneled switch, sync with the SBC |
| SBC | [oc-plugin manager for SBC](https://github.com/pappicio/oc-plugin-manager-for-SBC-) | `oc-plugin` on the SBC: installs and starts its plugins |
| SBC | [oc-tunneled-mode-monitor](https://github.com/pappicio/oc-tunneled-mode-monitor) | dashboard of the SBC, SoC / tunneled switch, sync with the Creator |

The two machines find each other with OpenCreator's own link ([oc-plugin link](https://opencreatorcfw.github.io/cfw/rpi-klipper/link/)): mDNS is not needed any more. The plugins opencreator-mdns and oc-tunneled-mdns are removed when all the plugins on both machines are up to date.

For itself, this plugin also installs or checks:

- Apprise in its own Python environment on the Creator, and the Mainsail menu entry
- if you turn it on, its page on the touchscreen (removed with the plugin)
- on the SBC, nothing: it only checks that the Mode Monitor there can report the macros

- **At install** it asks if an SBC is connected. If yes, it asks IP address (suggested when the two are linked), user `[pi]`,
  SSH port `[22]` and password. Without an SBC, only the Creator side is installed.
- What is already there is updated only when its repository has a newer version; its settings stay. The password goes to `ssh` only and is not stored.
- **An update** asks for the other machine only if something is missing there or too old, or for its own part described above.
- If the other machine is off or the password is wrong, this plugin is installed all the same.
- During a print nothing of this is installed. To run the check later, from the plugin folder: `sh scripts/oc-peer.sh`
- **Uninstalling** removes only this plugin, never the ones in the table.
