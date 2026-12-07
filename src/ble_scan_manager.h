#pragma once
#include "esp_gap_ble_api.h"

// Multi-consumer wrapper around the ESP-IDF BLE scan API.
//
// The ESP32 BT controller exposes a single GAP callback slot — the last call
// to esp_ble_gap_register_callback() wins. This module owns that single slot
// and dispatches each scan-result event to every registered consumer, so the
// wardriver and AirTag sniffer (and future features) can scan in parallel
// without trampling each other.
//
// The BT controller and Bluedroid stack are brought up on the first add and
// torn down on the last remove (reference-counted). Consumers are only called
// for actual inquiry-response scan results (ESP_GAP_SEARCH_INQ_RES_EVT) — the
// manager handles the SCAN_PARAM_SET_COMPLETE → start_scanning hand-off.

typedef void (*ble_scan_cb_t)(esp_ble_gap_cb_param_t *param);

// Why a ble_scan_add() call failed. Queryable via ble_scan_last_error() so the
// caller can show the user a specific "free the other radio" hint instead of a
// dead toggle.
typedef enum {
    BLE_SCAN_OK = 0,           // add succeeded (or was already registered)
    BLE_SCAN_ERR_WIFI_ACTIVE,  // WiFi radio is up; the BLE controller cannot
                               // coexist with it on this board's internal SRAM
    BLE_SCAN_ERR_NO_SLOTS,     // consumer table full
    BLE_SCAN_ERR_CONTROLLER,   // controller / Bluedroid bring-up failed
} ble_scan_err_t;

// Feed one GAP event through the scan manager's dispatcher (scan re-arm +
// fan-out to every registered consumer). Bluedroid has a SINGLE GAP callback
// slot and the last esp_ble_gap_register_callback() call wins, so any other
// module that takes that slot (ANCS for iOS notifications, the ANS trampoline
// for Android ones) MUST call this first from its own GAP callback. That keeps
// the detectors' scan results flowing whoever owns the slot — before v3.0.1
// the slot was silently stolen and every detector went blind while Notify ran.
void ble_gap_route(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param);

// Pin the BT controller up for the rest of this boot. Called by the
// notification stacks (ANCS / ANS) the first time they come up: their GATT
// state lives on the shared Bluedroid instance, so the scan manager must no
// longer tear the controller down when its own last consumer leaves (the
// reverse — Notify tearing the stack down under the scanners — is what crashed
// and then blackscreen-looped the watch in v3.0.0). With the boot keep-alive
// (ARGUS_RADIO_COEXIST) the controller is up for the watch's life anyway; this
// pin covers the keepalive-less fallback the same way.
void ble_stack_pin();

// Register a consumer. Idempotent — calling twice with the same cb is a no-op.
// Returns false and sets ble_scan_last_error() if:
//   - WiFi is currently up (BLE_SCAN_ERR_WIFI_ACTIVE) — bringing the BLE
//     controller up while WiFi holds the internal SRAM HANGS inside
//     esp_bt_controller_enable(), so we refuse BEFORE that call rather than
//     freeze the watch. Turn WiFi off first.
//   - the consumer table is full (BLE_SCAN_ERR_NO_SLOTS), or
//   - the controller fails to come up on the first add (BLE_SCAN_ERR_CONTROLLER).
bool ble_scan_add(ble_scan_cb_t cb);

// Reason the most recent ble_scan_add() returned false (BLE_SCAN_OK on success).
ble_scan_err_t ble_scan_last_error();

// Unregister a consumer. The controller is torn down when the last consumer
// is removed — unless ble_stack_pin() ran this boot (a notification stack
// shares the controller; see above), in which case it stays up.
void ble_scan_remove(ble_scan_cb_t cb);

// Bring the BLE controller up ONCE at boot and keep it up for the app's life.
// Call this early in setup() (before WiFi is used). It moves the slow, UI-freezing
// controller/stack init to boot, avoids WiFi/BT coexistence failures (BLE inits
// first), and makes the Bluetooth toggle + detectors instant — they just add/remove
// scan consumers on an already-running controller instead of re-initialising it.
void ble_scan_boot_keepalive();

// True if at least one consumer is registered.
bool ble_scan_active();

// How many consumers are currently registered. Useful for status UIs
// that want to surface "N scanners running" instead of just on/off.
int  ble_scan_consumer_count();

// True while the receiver is actually scanning for a real consumer (detector,
// BT toggle, analyzer...). The boot keep-alive alone does not count: it holds
// the controller up for coexistence but leaves the radio idle.
bool ble_scan_is_scanning();

// Consumers that actually need the scan (everything except the boot keep-alive).
// Piggyback consumers must count these, not ble_scan_consumer_count(), or the
// permanent keep-alive makes them attach and restart the scan on their own.
int  ble_scan_real_consumer_count();

// Switch the scan duty cycle. low = true stretches the interval between listen
// windows (~15% on-air instead of ~60%) to save receiver current while the
// watch screen is off; low = false restores the responsive foreground duty.
// A live scan is reprogrammed immediately; otherwise the choice is remembered
// and applied the next time the controller comes up. Safe to call any time
// (no-op when WiFi holds the radio or nothing is scanning).
void ble_scan_set_low_duty(bool low);
