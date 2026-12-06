#pragma once
#include <Arduino.h>

// Shared "WiFi session": pauses phone notifications (WiFi and BLE cannot run
// at once), joins WiFi, and later turns WiFi off and brings notifications back.
enum class RadioLink { Off, Starting, Joining, Ready, Failed };

void        radio_link_begin(const char *ssid, const char *password);
RadioLink   radio_link_poll();      // call every ~200 ms
const char *radio_link_error();     // reason when Failed
bool        radio_link_end();       // false = notifications could not be restored

// Blocking HTTP call (only when Ready). Returns HTTP code or a negative error.
int    radio_http(const char *method, const char *url, const char *body, String *out_body);
String radio_http_error(int code);  // human text for a code