#pragma once
#include <stddef.h>

// Shared reader for /HttpRequests/config.txt (wifi, hq, token).
// One place to parse it; hue_screen and http_requests will move here later.
struct HqConfig {
    char wifi[33];
    char hq[96];      // base URL, trailing '/' stripped
    char token[64];
    char ota[33];     // ArduinoOTA upload password (firmware over WiFi)
};

bool hq_config_load(HqConfig *c);   // false = SD busy / file missing
// Builds "{hq}{path}?token={token}". false = no hq or URL too long.
bool hq_config_url(const HqConfig *c, const char *path, char *out, size_t n);