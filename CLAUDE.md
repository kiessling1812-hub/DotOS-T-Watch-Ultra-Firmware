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
  Needs MinGW `g++` (MSYS2 under `C:\msys64`); not installed on the main PC as of 2026-12, so say so
  when tests could not run.
- Flash budget: app slot is 4 MB, build is ~81%. Mention it if a change adds a lot.

## Branches
- For each new task create a feature branch from `my-dotos` (e.g. `nfc-settings-toggle`).
- Merge into `my-dotos` only after the user has tested it on the watch and says so.
- **Never commit to `main`** (holds upstream binaries) and never merge into it.
- Show `git diff --stat` before committing; commit only when the user says it works.

## Code map (src/)
- `main.cpp` (~6k lines): `setup()`, `loop()`, clock screen, BOOT button (`do_boot_back_action()`),
  dimming, Always On face (`aod_*`), `idle_sleep_blocker()` / `idle_light_sleep()`, `nfc_bg_tick()`, `motion_wake_poll()`.
- `hq_config.{h,cpp}`: reads `/HttpRequests/config.txt` from SD (`wifi`, `hq`, `token`, `ota`, `requests_file`).
- `radio_link.{h,cpp}`: shared Wi-Fi session (pauses BLE → Wi-Fi → restores).
- `http_requests.{h,cpp}`: HTTP Requests app, hacker animation, ACCESS GRANTED/DENIED.
- `hue_screen.{h,cpp}`: Hue rooms/lights via Home HQ.
- `movie_sync_screen.{h,cpp}`: Movie Sync app, download progress of the NAS (Bitport -> NAS)
  via `GET {hq}/movies/status` every 5 s while open; WiFi off after 3 min without touches.
  Reply parser in header-only `movie_status.h` (host test `test_movie_status.cpp`).
- `weather.{h,cpp}`: hourly outdoor temperature for the Always On face (`GET {hq}/weather`), reply
  parser in header-only `weather_reply.h` (host test `test_weather_reply.cpp`).
- `nfc_screen.{h,cpp}`: NFC screen + background wake-up mode (`nfc_bg_*`), sends `POST {hq}/nfc/{UID}`.
- `ota_screen.{h,cpp}`: ArduinoOTA screen.
- `apps_screen.cpp` (app list), `dot_tiles.cpp` (Dot-face quick slots: 5, NVS `slot0..slot4`), `settings_screen.cpp` (System Info),
  `drain_stats.h` (battery drain tracker), `boot_guard.cpp`, `boot_prefs.cpp`.
- `flip_rec_screen.{h,cpp}`: Flip Rec app, labelled accel/gyro samples to `/FlipRec/*.csv` on SD
  (for tuning flip-to-off; the folder is git-ignored).
- `timer_screen.{h,cpp}`: Timer app in the Always On style (dot arc on top, dot-matrix MM:SS,
  outlined buttons); `timer_arc_state()` feeds the AOD arc too.
- `dot_draw.h`: shared dot drawing — Dot-face time geometry, `dot_plot_disc()`, timer arc path
  `dot_tarc_xy()` (Dot face, AOD, Timer). Change the arc here, not in each screen.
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
- Always On (Settings > Battery, file key `aod`): replaces the fully-off panel. `s_display_off` stays
  true underneath (light sleep, 80 MHz, LVGL refresh paused), but the panel is not slept: it holds the
  AOD face drawn on the wake blocker, redrawn once a minute with `lv_refr_now()`. `s_aod` = the face is
  showing. Wake: double tap shows a slider, slide to wake; BOOT, notifications, NFC, charger wake
  directly; wrist motion does not. Below 20% battery the panel goes fully black instead.
  Any new screen-off code must handle `s_aod` (the panel is still lit).
- AOD face: dot time 1.15x, battery line inside the edge (length = %, rounded corners 100/90 px
  matching the cut corners), %, temperature in small 5x7 dot digits. Battery colour: grey > 50%,
  amber 20-50%, red < 20%, green on the charger.
  Gold rune line at the bottom (original elvish-style cursive, not a copy of the Ring text):
  alpha mask `src/aod_runes.h`, regenerate with `python tools/gen_aod_runes.py` (needs Edge + Pillow).
  Running timer: 36-dot arc along the top corners (lit = time left, `timer_arc_state()`), minutes
  in place of the temperature; last minute amber, in seconds. Only the top repaints when it changes.
  Arc geometry/colours live in dot_draw.h (shared with the Timer screen).
- Weather fetch runs only with AOD on, panel off/AOD, WiFi free and Notify off; uses the saved GPS
  fix (NVS `argusloc`, shared with Auto brightness), rounded to 0.1 deg. No fix ever -> "--".
- Facewatch and Dot-face tiles live only in NVS; `boot_guard` wipes NVS after 3 failed boots.
- Secrets (Wi-Fi, tokens, OTA password) never go into the repo — SD `config.txt` or env vars only.
- VS Code red squiggles can be stale IntelliSense — trust the PlatformIO build.

## Home HQ (separate private repo)
FastAPI server on a Raspberry Pi. The watch calls: `GET /requests.txt?token=`, `GET /hue/status`,
`GET /weather?token=&lat=&lon=` (plain-text whole degrees C, from Open-Meteo, cached 15 min),
`GET /movies/status?token=` (one line `state|name|%|done_gb|total_gb|MB/s|min_left|queued`),
`POST /hue/{on,off,blink}`, `POST /nfc/{uid}?token=`. Plain-text replies are shown on the watch.

## Home network diagram
Memo board of all home nodes and links: https://whimsical.com/GFDYZpnVgpu5bvYUw5SEsj
(Pi red, PC blue, NAS green, watch yellow). When a change adds or changes a node, route, token,
env var, port or deploy step, update the board (flowchart + secrets table) in the same task.
