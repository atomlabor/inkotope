# Inkotope – by Atomlabor

![Inkotope on the reTerminal Sticky](assets/Inkotope_OS.jpg)

**Inkotope** is an open firmware for the **Seeed Studio reTerminal Sticky** (ESP32-S3, 800×480 e-paper, touch, three buttons).
It is built with [ESPHome](https://esphome.io) and adds a small **Lua 5.4 app runtime**, so apps can be added or updated from
the SD card without reflashing.

The interface is English by default; German can be selected on the device.

How it came about: **[Inkotope OS in the Atomlabor Blog](https://blog.atomlabor.de/2026/12/inkotope-os-reterminal-sticky.html)** (German).

*Deutsch: siehe [unten](#deutsch).*

## Features

- **Clock home screen** – classic, minimal or analog, optional logo, night mode. A note or the to-do list can be pinned next to the clock.
- **Home Assistant** – dashboard driven by `/dashboard.json` on the SD card (toggles, sensors, blinds, actions, sub-pages),
  Spotify "now playing" with cover, calendar & weather page, departures page. Works on the local network via the ESPHome API
  and, optionally, remotely through your Home Assistant URL with a long-lived access token (stored on the device only).
- **SD card** – EPUB and TXT reader (hyphenation, justification, footnotes, bookmarks, go to %), image viewer and photo frame
  (fit or fill), bookshelf with covers, file manager (rename, move, copy, multi-select).
- **Files via Wi-Fi** – browser file manager at `http://inkotope.local/dateien`: upload, download, view, rename, move, copy,
  automatic photo resizing, and a to-do list editor. English and German.
- **Input** – on-screen keyboard (QWERTZ/QWERTY, DE/EN) and Bluetooth LE keyboards (German or US layout, AltGr, key repeat).
- **Apps included** – Notes & to-dos, calculator, *10 000* dice game (shake the Sticky to roll), Wi-Fi setup, Teletext viewer.
- **More** – automatic rotation (accelerometer), timer and Pomodoro, quick-settings bar (Wi-Fi, Bluetooth), battery level.

## Screenshots

<table>
  <tr>
    <td align="center" width="33%"><img src="docs/screenshots/IMG_20261214_100705983_HDR.jpg" alt="Clock home screen with logo" width="260"><br><sub>Clock home screen</sub></td>
    <td align="center" width="33%"><img src="docs/screenshots/IMG_20261214_100710245_HDR.jpg" alt="Main menu with bookshelf" width="260"><br><sub>Menu with bookshelf</sub></td>
    <td align="center" width="33%"><img src="docs/screenshots/IMG_20261214_100716696_HDR.jpg" alt="Home Assistant dashboard" width="260"><br><sub>Home Assistant dashboard</sub></td>
  </tr>
  <tr>
    <td align="center" width="33%"><img src="docs/screenshots/IMG_20261214_100817753.jpg" alt="Spotify now playing with cover" width="260"><br><sub>Spotify – now playing</sub></td>
    <td align="center" width="33%"><img src="docs/screenshots/IMG_20261214_100824017.jpg" alt="App list" width="260"><br><sub>Lua apps</sub></td>
    <td align="center" width="33%"><img src="docs/screenshots/IMG_20261214_100842769_HDR.jpg" alt="Settings screen" width="260"><br><sub>Settings</sub></td>
  </tr>
</table>

## Hardware

- Seeed Studio reTerminal Sticky (SSD1677 display controller).
- **Not yet tested** on units with the newer **SSD2677** display controller (Seeed ships these since about November 2026).
- microSD card (FAT32) for books, pictures, apps and `dashboard.json`.

## Install from the browser

Open **[atomlabor.github.io/inkotope](https://atomlabor.github.io/inkotope/)** in Chrome or Edge, connect the Sticky via
USB-C and click *Install*. The page always offers the latest build from `main`. Release images are on the
[Releases page](https://github.com/atomlabor/inkotope/releases): `inkotope.factory.bin` for a first install over USB
(written at offset `0x0`), `inkotope.ota.bin` for updates through the web interface.

## Build and flash

Requires ESPHome 2026.11 or newer.

```sh
esphome compile inkotope.yaml
esphome upload inkotope.yaml          # first time via USB-C
```

Later updates can be installed over the air: open `http://inkotope.local/` and upload the `.ota.bin`.

The GitHub workflow in `.github/workflows/build.yml` compiles the firmware on every push, publishes the browser installer
from `main` on GitHub Pages and creates a release with the firmware files for every tag `v*`.

## First start

1. The Sticky opens the Wi-Fi access point **Inkotope-Setup**. Connect to it and choose your Wi-Fi network.
2. Follow the setup on the device screen (language, optional Home Assistant).
3. Copy books, pictures and apps to the SD card – or use `http://inkotope.local/dateien` in your browser.

### Time zone, portrait mode

*Settings → Time & Display*: pick your time zone (default: Automatic = from Home Assistant, otherwise Berlin) and the
screen orientation – Automatic (follows the accelerometer), Landscape or Portrait. Clock, timer and Pomodoro have
layouts for both orientations. The quick bar (swipe down from the top) has a rotation toggle as well.

### Bluetooth keyboard

Only **Bluetooth LE** (Low Energy) keyboards work; classic-only Bluetooth keyboards do not.

1. *Settings → General → Bluetooth → Devices ›* (or the BT tile in the quick bar) and turn BT on.
2. Put the keyboard into pairing mode – usually hold its Bluetooth/Fn key until the light blinks.
3. Tap *Scan*, then tap your keyboard in the list.
4. Choose the layout: QWERTY (US) or QWERTZ (German).

Then open *Notes* and type. While a keyboard is connected the on-screen keyboard stays hidden; *On-screen keys*
brings it back.

### Home Assistant dashboard

Copy [`dashboard.example.json`](dashboard.example.json) to the SD card as `/dashboard.json` and adjust the entity IDs.
Special pages:

| Page id | Keys | Shows |
|---|---|---|
| `rollos` | `covers`: up to 3 `{ "entity", "label" }` | blinds with open / stop / close |
| `kalender` | `weather_entity` | calendar and weather |
| `bus` | `stops`: up to 2 `{ "entity", "label" }`, `refresh_service` | departures |

Your personal `dashboard.json` is listed in `.gitignore` and never belongs in the repository.

### Remote access

In the **Wi-Fi** app, choose *Home Assistant on the go* and enter your Home Assistant URL and a long-lived access token
(Home Assistant → Profile → Security). Both are stored in the device's flash only, never in the firmware.

## Lua apps

Apps live in `/apps/<name>/index.lua` on the SD card (a ZIP uploaded to `/apps` is installed automatically).
The runtime offers drawing, touch and key input, storage, SD access, HTTP, Home Assistant calls, the on-screen keyboard,
the accelerometer (`ctx.motion`, including a `"shake"` key event) and pinning text to the clock (`ctx.clock_pin`).
See `components/inkapp/prelude.lua` for the full API and the bundled apps in `apps/` for examples.

## Security note

The setup access point and the web interface (including firmware upload) are not password-protected, so anyone on the
same network can reach them. Use Inkotope in a trusted network, or add passwords in `inkotope.yaml`
(`wifi: ap: password`, `web_server: auth`).

## License

Inkotope is released under the [MIT License](LICENSE). Third-party components and their licenses are listed in
[THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md).

---

## Deutsch

**Inkotope** ist eine offene Firmware für das **Seeed Studio reTerminal Sticky**. Sie basiert auf ESPHome und bringt eine
kleine **Lua-5.4-App-Plattform** mit: Apps lassen sich über die SD-Karte ergänzen, ohne neu zu flashen.

Wie es dazu kam: **[Inkotope OS im Atomlabor Blog](https://blog.atomlabor.de/2026/12/inkotope-os-reterminal-sticky.html)**.

Funktionen: Uhr als Startseite (mit angehefteter Notiz oder To-Do-Liste), Home-Assistant-Dashboard über
`/dashboard.json`, EPUB-Reader, Bildbetrachter und Bilderrahmen, Dateiverwaltung im Browser unter
`http://inkotope.local/dateien`, Bildschirmtastatur und Bluetooth-Tastatur, Notizen & To-Dos, Taschenrechner,
Würfelspiel *10 000* (Würfeln durch Schütteln), automatische Drehung, Timer und Pomodoro.

Installation im Browser: [atomlabor.github.io/inkotope](https://atomlabor.github.io/inkotope/) in Chrome oder Edge öffnen,
Sticky per USB-C anschließen, *Install* klicken. Firmware-Dateien gibt es auch unter
[Releases](https://github.com/atomlabor/inkotope/releases).

Einrichtung: Mit dem WLAN **Inkotope-Setup** verbinden, Heimnetz wählen, dann der Einrichtung auf dem Display folgen.
Die Sprache lässt sich auf dem Gerät auf Deutsch umstellen.

Zeitzone und Hochformat: *Einstellungen → Zeit & Lage*. Bluetooth-Tastatur (nur Bluetooth LE): *Einstellungen → Allgemein →
Geräte ›*, BT an, Tastatur in den Kopplungsmodus bringen, *Suchen*, Tastatur antippen, QWERTZ oder QWERTY wählen.

**Bilder:** siehe [Screenshots](#screenshots).

Hinweis: Auf Geräten mit dem neueren Display-Controller **SSD2677** ist Inkotope noch nicht getestet.
