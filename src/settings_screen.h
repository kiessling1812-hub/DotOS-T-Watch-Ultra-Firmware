#pragma once
#include <lvgl.h>

void settings_screen_create();
void settings_screen_show();
bool settings_screen_is_active();

// Read /Settings/settings.txt from the SD card (if mounted) and apply each
// value to the widgets and clock-screen setters. Safe to call when no card
// or no file exists — it just does nothing.
void settings_screen_load();

// Re-apply SD-persisted step goal + vibration intensity. Call once at boot AFTER
// health_boot_restore() and haptic_boot_restore() so the SD value (which survives
// a re-flash) wins over the NVS value (which a flash erases).
void settings_apply_persisted_late();

// Read by the screenshot module's poll loop to decide whether a 3 s touch
// should fire a capture. Returns the AND of the user's "Screenshot long
// press" switch state and SD availability — so when the card unmounts the
// feature goes silent even if the switch hasn't been visibly cleared yet.
bool settings_get_screenshot_long_press();

// Re-evaluate the SD-dependent state of the screenshot row: enables the
// switch when a card is mounted and disables (greys + forces off) when
// the card is gone or USB-SD has claimed it. Called from the main loop's
// SD-state-change branch and once at boot, so the toggle never lies
// about whether the feature can actually write a file right now.
void settings_screen_apply_sd_state();

// Open (true) or close (false) every Settings section at once.
void settings_screen_expand_all(bool open);

// Persist the current settings to /Settings/settings.txt now. Exposed for the
// Facewatch Customize screen, which owns the Show Day / Show Date toggles but
// stores their state here. Safe only after settings_screen_create() (boot).
void settings_persist_now();

// Active (undimmed) display brightness, 1..DEVICE_MAX_BRIGHTNESS_LEVEL. The dim
// timer restores this, not the hardware maximum, when the watch wakes.
int settings_get_brightness();

// Set the active brightness from anywhere (e.g. the notification shade): applies
// it, keeps the Settings slider + % label in sync, and persists it when `save`.
void settings_set_brightness(int level, bool save);

// "Auto turn off display" (Settings > Battery): once the screen has dimmed, switch
// the panel fully off after 1 minute without any input. set applies it at once and
// persists it with the other settings (the file key is still "batt_saver").
bool settings_get_auto_off_display();
void settings_set_auto_off_display(bool on);

// "Always On display" (Settings > Battery): instead of going black, the screen
// shows a minimal clock at the Dimmed brightness. Persisted as "aod".
bool settings_get_aod();
void settings_set_aod(bool on);
