#pragma once
//
// dot_tiles.h - the five user-selectable quick slots on the Dot watchface.
//
// Two slots sit on the top row (y=130): when the watch is unplugged the idle USB
// dot line carries no information, so it is replaced by them; when USB is
// present the charge/data wave takes that row back. Three more slots sit on the
// bottom row between the date and the battery bar and are always shown.
// The wearer picks each slot once (tap a slot -> choose an indicator); the
// choices persist in NVS so they survive a reboot.
//
// This is the pure MODEL + persistence only (no LVGL): which indicator each
// slot holds, loaded/saved from NVS. The Dot face renders it and drives the
// picker. Kinds are a small stable enum so the stored bytes keep meaning across
// firmware updates - only ever append new kinds before DOT_TILE__COUNT.
#include <cstdint>

enum DotTileKind : uint8_t {
    DOT_TILE_NONE      = 0,   // empty slot (shows a "tap to choose" prompt)
    DOT_TILE_SLEEP     = 1,   // sleep score
    DOT_TILE_STEP_GOAL = 2,   // daily step goal progress (%)
    DOT_TILE_STEPS     = 3,   // daily steps
    DOT_TILE_BPM       = 4,   // heart rate, highest/lowest over a recent window
    DOT_TILE_MESH      = 5,   // button: open the Meshtastic (LoRa) chat
    DOT_TILE_FIND      = 6,   // button: ring the phone (Find) with one tap
    DOT_TILE_LIGHT     = 7,  // button: turn the screen into a flashlight
    DOT_TILE_HUE       = 8,   // button: open the Hue screen (via Home HQ)
    DOT_TILE_OTA       = 9,   // button: open Firmware OTA
    DOT_TILE_SD_WEB    = 10,  // button: open SD over WiFi
    DOT_TILE_HTTP      = 11,  // button: open HTTP Requests
    DOT_TILE__COUNT           // keep last
};

// 0 = top-left, 1 = top-right (hidden while USB is in), 2/3/4 = bottom
// left/centre/right (always shown). NVS keys are slot0..slot4.
static constexpr int DOT_TILE_SLOTS = 5;

// Load the saved slot choices from NVS. Call once at boot, after the hardware
// is up and Preferences is usable. Unset slots read as DOT_TILE_NONE.
void dot_tiles_boot_restore();

// Current indicator for a slot (0..DOT_TILE_SLOTS-1). DOT_TILE_NONE when unset
// or the slot index is out of range.
DotTileKind dot_tiles_get(int slot);

// Set + persist a slot's indicator. Enforces exclusivity: a non-empty indicator
// can occupy only one slot at a time, so any OTHER slot holding the same kind is
// cleared first. Out-of-range slots and kinds are ignored / coerced to NONE.
void dot_tiles_set(int slot, DotTileKind kind);
