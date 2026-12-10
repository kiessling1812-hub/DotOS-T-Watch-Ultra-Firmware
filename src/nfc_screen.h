#pragma once
#include <lvgl.h>

void nfc_screen_create();
void nfc_screen_restore_power();
void nfc_screen_show();
bool nfc_screen_is_active();
void nfc_screen_worker(); // call from loop() — no-op when idle
void nfc_screen_quick_scan();          // BOOT from the clock: power on + scan
bool nfc_screen_opened_from_clock();   // BOOT on NFC screen should return to clock

// Background tag watch (ST25R3916 low-power wake-up mode), driven by main.cpp
void nfc_bg_arm();          // power NFC + start wake-up mode (no-op if NFC is in use)
void nfc_bg_disarm();       // stop + power off (only if we armed it)
bool nfc_bg_is_armed();
bool nfc_bg_is_waiting();   // armed AND chip in wake-up mode -> ESP32 may sleep
bool nfc_bg_worker();       // call from loop(); true = a tag was just read
void nfc_bg_send();         // send the tag just read to HQ (after the screen is on)
uint32_t nfc_bg_wakes();    // antenna wake-ups since boot (real + false)
uint32_t nfc_bg_reads();    // tags actually read since boot