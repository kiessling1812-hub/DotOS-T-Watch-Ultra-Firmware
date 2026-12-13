# CLAUDE.md — DotOS fork for LilyGO T-Watch Ultra

Personal fork of DotOS v3.0.1 (ARGUS-based) for the LilyGO T-Watch Ultra (ESP32-S3).
Arduino framework + LVGL, built with PlatformIO in VS Code on Windows.

## How we work
- Reply to the user in **Russian**. Code, comments, commit messages and UI strings in English.
- The user defines behaviour and tests on the watch; Claude writes the C++. The user reads code
  roughly but is not a C++ expert: explain *what* changed and *why* in a few plain sentences.
- Plans are often worked out in a separate browser chat and pasted here as a task.
  Implement the pasted plan; if it contradicts the current code, stop and say so before editing.
- **Every code edit needs the user's approval first.** Show each edit (file + snippet/diff) with a
  short comment in Russian on what it does; apply only the edits the user approves.
- Work on a feature branch. One logical change at a time; after it builds, tell the user what to test.
- UI names must be understandable to non-technical users (e.g. "HTTP Requests", not "Shortcuts").
- Before replacing a whole function, re-read the current version in the file — never rewrite from memory
  (a stale rewrite once silently dropped NFC wake-up code).

## Build & flash
- Envs in `platformio.ini`: `twatch_ultra` (USB cable) and `twatch_ultra_ota` (**default**, over Wi-Fi).
- Build: `pio run`. OTA upload: `pio run -e twatch_ultra_ota -t upload` — the watch must be on
  Apps → APPS → Firmware OTA. Needs env vars `TWATCH_IP`, `TWATCH_OTA_PASS` (kept out of the repo).
- Ask the user before uploading; they decide when the watch is ready.
- A change to the OTA / reboot code itself must be flashed **by cable** once.
- Serial log: `pio device monitor -p COM7 -b 115200` (COM6 = ROM download mode).
- Host unit tests (pure logic, no watch): `bash test/run.sh`. Add a test there for new pure logic.
- Flash budget: app slot is 4 MB, build is ~79%. Mention it if a change adds a lot.

## Branches
- For each new task create a feature branch from `my-dotos` (e.g. `nfc-settings-toggle`).
- Merge into `my-dotos` only after the user has tested it on the watch and says so.
- **Never commit to `main`** (holds upstream binaries) and never merge into it.
- Show `git diff --stat` before committing; commit only when the user says it works.

## Code map (src/)
- `main.cpp` (~5k lines): `setup()`, `loop()`, clock screen, BOOT button (`do_boot_back_action()`),
  dimming, `idle_sleep_blocker()` / `idle_light_sleep()`, `nfc_bg_tick()`, `motion_wake_poll()`.
- `hq_config.{h,cpp}`: reads `/HttpRequests/config.txt` from SD (`wifi`, `hq`, `token`, `ota`, `requests_file`).
- `radio_link.{h,cpp}`: shared Wi-Fi session (pauses BLE → Wi-Fi → restores).
- `http_requests.{h,cpp}`: HTTP Requests app, hacker animation, ACCESS GRANTED/DENIED.
- `hue_screen.{h,cpp}`: Hue rooms/lights via Home HQ.
- `nfc_screen.{h,cpp}`: NFC screen + background wake-up mode (`nfc_bg_*`), sends `POST {hq}/nfc/{UID}`.
- `ota_screen.{h,cpp}`: ArduinoOTA screen.
- `apps_screen.cpp` (app list), `dot_tiles.cpp` (Dot-face quick slots: 5, NVS `slot0..slot4`), `settings_screen.cpp` (System Info),
  `drain_stats.h` (battery drain tracker), `boot_guard.cpp`, `boot_prefs.cpp`.
- `flip_rec_screen.{h,cpp}`: Flip Rec app, labelled accel/gyro samples to `/FlipRec/*.csv` on SD
  (for tuning flip-to-off; the folder is git-ignored).
- `lib/LilyGoLib` — board library (we patched it: `resumeIrqsAfterSleep()`). `lib/NFC-RFAL-fork`, `lib/ST25R3916-fork`.
- Partitions: `boards/partitions_argus_16mb.csv`.

## Hardware rules — do not break
- **Never call `ESP.restart()`**: it resets only the CPU, peripherals keep state → boot loop.
  Reboot with `instance.pmu.reset()`.
- Wi-Fi and BLE cannot run together on this firmware. Keep `ARGUS_RADIO_COEXIST` = 1.
- Battery is the top priority (goal ≥ 24 h). No always-on BLE: the keep-alive is removed on purpose.
  The CPU light-sleeps with the screen off; any new background feature must not block
  `idle_sleep_blocker()` without a good reason — say so explicitly if it does.
- Enabling Notify from the shade needs slide-to-confirm; Notify default is OFF on a fresh NVS.
- `initPMU()` powers all rails at boot; `setup()` turns off GPS, speaker, NFC and puts LoRa to sleep.
  New features power their own rail on demand and off again.
- Wake sources in light sleep: touch (GPIO12), PMU (GPIO7), BOOT (GPIO0), NFC_INT (GPIO5, high),
  SENSOR_INT (GPIO8, high). Edges during sleep are lost — re-check pin levels after wake.
- New Dot-face button tiles in `on_dot_tile_short` go **before** `open_tile_picker(s)`.
  Dot face has 5 quick slots: 0/1 top (hidden while USB is in), 2/3/4 bottom (always shown).
  New kinds are appended before `DOT_TILE__COUNT` (stored in NVS - never renumber).
  An app opened from a slot returns to the clock on swipe right via `screen_opened_from_dot_slot()`;
  an app with its own swipe handler must check it too (see `meshtastic_screen.cpp`).
- BHI260 streams are shared and ref-counted: `clock_accel_hold()` (ACCEL_PASSTHROUGH, motion wake)
  and `clock_gyro_hold()` (GYRO_CORRECTED 50 Hz). Never configure/disable them from a screen —
  hold, and add your own `onResultEvent` callback for every sample.
- Flip-to-off (`on_flip_gyro` in `main.cpp`): gyro-X flick away (+) and back (−) on the lit clock face.
  Angle/peak come from Motion sensitivity (`kFlipAngleDeg`, `kFlipPeakDps`). The gyro is held
  only on the lit clock face, so it is off while asleep. `FLIP_DEBUG` logs one `[flip]` line per lobe.
- Facewatch and Dot-face tiles live only in NVS; `boot_guard` wipes NVS after 3 failed boots.
- Secrets (Wi-Fi, tokens, OTA password) never go into the repo — SD `config.txt` or env vars only.
- VS Code red squiggles can be stale IntelliSense — trust the PlatformIO build.

## Home HQ (separate private repo)
FastAPI server on a Raspberry Pi. The watch calls: `GET /requests.txt?token=`, `GET /hue/status`,
`POST /hue/{on,off,blink}`, `POST /nfc/{uid}?token=`. Plain-text replies are shown on the watch.
