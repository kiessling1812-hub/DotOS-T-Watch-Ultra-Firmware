# DotOS — Home Edition

A personal fork of **[DotOS](https://github.com/Holrigue/ARGUS-DotOS)** for the **LILYGO T-Watch Ultra** that turns the watch into a **remote control for the home**: tap an NFC sticker and the lights go on, flip Hue rooms from the wrist, fire any HTTP request at your own home server, and flash new firmware over Wi-Fi without ever taking the watch off. Along the way it got a serious **battery rework**: the CPU now actually sleeps.

> Everything DotOS, ARGUS and `13:37` do is still here (Dot watchface, Meshtastic, RF toolkit, detectors, …) — scroll down for the original DotOS README. This section only covers what the Home Edition adds.

## What this fork adds

### 🏷️ Hands-free NFC buttons
Stick cheap NTAG stickers around the flat. **Touch one with the watch, no button press needed**: the watch buzzes, sends the tag's UID to your home server, and shows the server's reply (e.g. `Kitchen: on`).
- The ST25R3916 sits in its **hardware wake-up mode**: it watches the antenna on its own timer with the RF field off and only wakes the ESP32 when something comes close. The CPU keeps light-sleeping in the meantime.
- Works with the screen off and on the clock face; disarmed inside other apps so it never fights the NFC / radio screens.
- Which tag does what is decided on the server (one text file), so re-assigning a sticker needs no reflash.

### 🌐 HTTP Requests app
A list of named HTTP requests on the SD card (`/HttpRequests/requests.txt`), each run with a "hacker" full-screen animation and an **ACCESS GRANTED / DENIED** verdict that shows the server's reply. The list can update itself from the server ("Update list").

### 💡 Hue control through your home server
A Hue screen with **Rooms / Lights** tabs and live on/off switches, also reachable as a Dot-face tile. The watch talks only to your home server, which talks to the Hue bridge — no Hue keys on the watch.

### 📡 Firmware updates over Wi-Fi (OTA)
**Apps → APPS → Firmware OTA** joins Wi-Fi and waits; on the PC just press **Upload** in PlatformIO (env `twatch_ultra_ota`). Progress bar on the wrist, then the watch restarts into the new image.
- Uses the existing two 4 MB app slots: the new image goes to the free slot and is only switched to after its MD5 check — a failed upload leaves the old firmware running.
- Password-protected (MD5 challenge, the password never crosses the network). Wi-Fi is off again as soon as you leave the screen.
- Restart goes through the **PMU** (`instance.pmu.reset()`), not `ESP.restart()`: a CPU-only reset leaves the sensors and display in a state the boot code does not expect, and the watch boot-loops.

### 🔋 Battery: the CPU finally sleeps
Stock firmware never put the ESP32-S3 to sleep and kept Bluetooth up all the time. This fork:
- **light-sleeps the CPU whenever the screen is off** and no radio is busy, waking on touch, BOOT, the power key, a wrist raise (BHI260 motion) or an NFC tag;
- powers down the rails nobody uses at boot (GPS, speaker amp, LoRa to sleep);
- brings Bluetooth up **only on demand** (BT screens, BLE detectors) instead of a permanent keep-alive;
- shows `Drain`, `Off` and `Sleep: N% (reason)` under Settings → System → System Info.

In our A/B test the idle drain dropped from **~6 %/h to ~1.2 %/h** — CPU sleep was the big win, not the radios. Trade-off: no permanent phone link. Notify (phone notifications) still works if you turn it on, but it keeps Bluetooth up and blocks sleep (~5× the drain).

### Small things
- **BOOT on the clock face = screen off** (any wake source turns it back on). Elsewhere BOOT is still "back", a long press still goes home.
- **Flashlight** Dot-face tile (swipe up/down = brightness).
- **Wrist-raise wake** works together with sleep.

## Home server protocol

The watch side is plain HTTP, so any small server will do (ours is a FastAPI app on a Raspberry Pi, not published). The watch calls:

| Call | Purpose | Reply |
|---|---|---|
| `GET {hq}/{requests_file}?token=…` | download the HTTP Requests list | text, one request per line |
| `POST {hq}/nfc/{UID}?token=…` | an NFC tag was touched (UID in hex, e.g. `04A1B2C3D4E5F6`) | short text shown on the watch |
| `GET {hq}/hue/status?token=…` | Hue rooms/lights | lines `kind\|name\|label\|on\|bri\|reachable` |
| `POST {hq}/hue/on` / `off` `?room=…` or `?light=…` `&token=…` | switch a room or light | 2xx = OK |

Watch config lives on the SD card in `/HttpRequests/config.txt`:

```ini
wifi          = MyHomeWiFi        # password comes from /Settings/wifi_passwords.txt
hq            = http://192.168.1.10:8080
token         = <shared secret, same as on the server>
requests_file = requests.txt
ota           = <firmware upload password>
```

`requests.txt` lines look like `Name | METHOD | URL`.

## OTA setup (PC side, once)

1. Flash this firmware once over USB (`twatch_ultra` env).
2. Add `ota = …` to `config.txt`.
3. Set two environment variables (kept out of the repo on purpose) and allow the upload port — in an **administrator** PowerShell:
   ```powershell
   setx TWATCH_OTA_PASS "same password as ota= on the watch"
   setx TWATCH_IP "192.168.x.y"        # shown on the Firmware OTA screen
   New-NetFirewallRule -DisplayName "T-Watch OTA 3233" -Direction Inbound -Protocol TCP -LocalPort 3233 -Profile Private -Action Allow
   ```
   Restart VS Code afterwards so PlatformIO sees the variables.
4. On the watch open **Firmware OTA**, then press **Upload** (`twatch_ultra_ota` is the default env). Cable flashing: Project Tasks → `twatch_ultra` → Upload.

Once a watch runs from `app1` (shown on the OTA screen), always flash by cable with the full set (`boot_app0.bin` included); writing only `firmware.bin` at `0x10000` won't be booted.

## Status

A hobby project, used daily on one watch. No prebuilt releases — build with PlatformIO. Issues and ideas are welcome.

---

*Original DotOS README below.*

---

# DotOS

**DotOS** is a [Nothing OS](https://nothing.tech/)–inspired firmware for the LILYGO T-Watch Ultra — an ESP32-S3 smartwatch (AMOLED, LoRa, GNSS, NFC, full sensor suite) reskinned around a monochrome-with-red **dot-matrix watchface**, a glanceable dashboard, and a phone **health bridge**, with the full ARGUS anti-surveillance / RF toolkit and a Meshtastic client one swipe away.

> **DotOS is a fork of [ARGUS](https://github.com/h4d35x0/argus), itself a fork of the phenomenal [`13:37` firmware by r3dfish](https://github.com/r3dfish/13-37).** The smartwatch core, the Meshtastic client, and the RF toolkit are their work; DotOS adds the Dot watchface, the companion health app, and a batch of daily-wear / notification / power refinements. Please star the originals — see [Credits](#credits).

> 🚀 **New here?** The **[Installation guide](INSTALL.md)** flashes your watch from the browser in about 5 minutes — no toolchain.
>
> 📖 Every screen, radio, protocol, pinout and hardware table in full detail lives in the **[Technical Reference](docs/REFERENCE.md)**. This README is the short version.

## Apps

**Daily wear**
- **Dot watchface** — Nothing-OS dot-matrix clock with a red accent rail, compact date, live status glyphs, and two customizable data tiles.
- **Health** — sleep score, steps, and heart-rate high/low mirrored from your phone over BLE.
- **Notify** — mirrors phone notifications to your wrist (iPhone via ANCS, Android via Gadgetbridge).
- **Night time** — quiet hours you choose: no vibration and no screen wake for notifications (alarms still ring).
- **Music** — local MP3/FLAC player that reads straight off the SD card, sorted by artist folder.
- **Level** — digital bubble level (centre bullseye plus horizontal and vertical vials) using the accelerometer.
- **Compass** — relative gyro heading with a Set-North pin (this board has no magnetometer).
- **GPS** — GNSS fix, satellite count, coordinates, and automatic timezone.
- **Alarm · Stopwatch · Timer · Calendar** — the timepiece hub, one swipe up from the clock.
- **Map / GPX Track** — follow a GPX route live on the watch (optional SD map tiles); routes can be pushed from the phone (e.g. shared from Gaia GPS).

**Mesh & radio**
- **Meshtastic** — LoRa mesh client: messages, nodes, DMs, traceroute, position requests, and a slippy map.
- **NFC** — read and write ISO 14443 / 15693 tags.
- **TPMS · Pager · APRS** — receive tire-pressure sensors, POCSAG/FLEX pages, and LoRa-APRS frames.
- **WiFi · Port Scanner** — survey and join networks, ping-sweep the LAN, and scan a host's ports.
- **Analyze** — WiFi / BLE / LoRa spectrum analyzers.
- **Wardriver** — logs WiFi APs and BLE devices with GPS to WiGLE-style CSV.
- **Mouse · USB SD** — use the watch as a BLE trackpad, or mount its SD card to a computer over USB-C.

**Anti-surveillance**
- **Threat Radar** — correlates tracker / AP sightings against your GPS movement to flag whether a device may be *following you*, with haptic and on-face alerts.
- **Detectors** — separated AirTag / Find My trackers, Flipper Zero, card skimmers, evil-twin APs, surveillance vendors (Flock / Axon / Ring), and a nearby-phone Human Detector.
- **Presence radar** — a live radar/sonar-style screen that visualises the people and devices detected around you right now.
- **HexHound** — a gamified recon "pet" that grows with the RF activity around you.

### Offense mode (optional)

A PIN-gated **Offense** mode groups the RF-*transmit* tools. It is **off by default, not recommended, and provided only for authorized security testing on hardware you own** — enabled solely at the user's explicit consent. Details are intentionally kept out of this README.

## What ARGUS keeps, and for how long

ARGUS is an anti-surveillance tool, so it owes you a straight answer about its
own data. Every detector writes a record to the SD card when it first alerts on
a contact: `/AirTag`, `/Flipper`, `/Skimmers`, `/EvilTwin` and `/ThreatRadar`
each keep a `discovered.txt`, and `/Flock` keeps one file per hit. A record
holds a timestamp, the device's MAC, signal details, and your position
**rounded to roughly 110 m** (not the full-precision fix, which is used for
detection but never written).

**Those records expire.** Retention is capped at **30 days** and **300 entries
per log**, oldest evicted first. The window is enforced every time a record is
appended and swept once at boot, so logs also age out on a watch that has not
detected anything in a month. **Settings** shows the live record count and
offers a one-tap **Clear detection logs**.

The MAC is stored in the clear, deliberately. This log is *your* evidence about
a device that followed *you*, and a hashed MAC cannot be matched against a
device you later physically identify. What is bounded is how long it is kept,
not how useful it is. The policy and the reasoning live in
[src/detect/log_retention.h](src/detect/log_retention.h) and are covered by the
host test suite.

Nothing leaves the watch on its own. The only outbound transmission tied to
detection is a 32-bit hashed tracker fingerprint on the Meshtastic mesh when a
tail reaches Confirmed, and only when the mesh is up. Position is never
broadcast unless you turn on **Broadcast Location**, which defaults to off.

## Companion app

[**ARGD-OS Dashboard**](https://github.com/Holrigue/ARGD-OS-Dashboard-APK-) (Android, Kotlin / Compose) reads sleep / steps / heart-rate from **Health Connect** and pushes them to the watch, relays phone notifications, and can push a GPX route to the watch — over a direct BLE link, no cloud. iOS needs no app for notifications (ANCS); the health bridge is Android-only for now.

## Hardware

LILYGO T-Watch Ultra: an **ESP32-S3** with a **2.06″ AMOLED**, **LoRa (SX1262)**, **GNSS**, **NFC**, a **6-axis IMU** (accel + gyro, no magnetometer), and a **1100 mAh** battery. It can be bought from [LilyGo](https://www.lilygo.cc/cpstlm) (the US version is the 915 MHz model).

**Screen — pixels and corners to consider.** The firmware renders to a full **410 × 502** framebuffer, but the round watch case masks it to a **~410 px circle**: the centre (about a 290 × 290 px square) is always safe, while the **top and bottom strips (~46 px each)** and the **corners** of any full-width element sit behind the bezel. Only ~64 % of the framebuffer is actually visible, so keep essential UI inside the disc.

Full pinouts, power channels, the component list, radio bands, power-consumption figures, and the exact visible-area geometry are in the [Technical Reference](docs/REFERENCE.md#display).

## Build & flash

Built with **PlatformIO**:

```bash
pio run              # build
pio run -t upload    # flash over USB-C (hold BOOT while connecting for download mode)
```

Prebuilt, flashable binaries **and a one-click web flasher** ship with every [Release](https://github.com/Holrigue/ARGUS-DotOS/releases). There is deliberately **no single merged image** (a merged image bricked a watch once by rewriting the bootloader's flash-mode byte). The full build notes, prebuilt-flashing steps (esptool offsets, `--flash_mode keep`), SD-card assets, crash forensics, and library patches are in the [Technical Reference](docs/REFERENCE.md#software--development).

## Credits

DotOS is a fork of **[ARGUS](https://github.com/h4d35x0/argus)**, itself a fork of **[`13:37`](https://github.com/r3dfish/13-37)** by **[r3dfish](https://github.com/r3dfish)**. The smartwatch core, the Meshtastic client, and the RF toolkit are theirs — DotOS layers on the Dot watchface, the companion health app, and the daily-wear / notification / power refinements. **The core is theirs.** If this project is useful to you, please go support the OGs!

Additional inspiration and thanks to **[sacriphanius](https://gitlab.com/sacriphanius)** and the **[SCR-Terminal](https://gitlab.com/sacriphanius/scr-terminal)** project, and to **[peter-neu](https://github.com/peter-neu)** and the **[OutdoorWatch](https://github.com/peter-neu/t-watch_ultra)** project.

Star them, build their projects, **THANK THEM.**

Thanks also to LILYGO for the hardware, the [Meshtastic](https://meshtastic.org/) project, and the maintainers of LVGL, RadioLib, LilyGoLib, and the other libraries this firmware stands on.



## License

MIT (see [LICENSE](LICENSE)) for everything under `src/`, `scripts/`, and the project configuration. DotOS retains the upstream projects' licenses and copyright where their code is used; the full third-party license list is in the [Technical Reference](docs/REFERENCE.md#third-party-licenses).

### Responsible use

This firmware includes RF-transmit and wireless-monitoring tools. Transmitting on regulated bands and capturing wireless traffic are subject to local law and licensing. Use it only on equipment and networks you own or are explicitly authorized to test, and for educational or defensive purposes. The anti-stalking features are an aid, not a safety guarantee: do not rely on ARGUS alone if you believe you are being followed — contact local authorities. Provided "as is", without warranty.
