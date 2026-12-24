// weather.cpp - see weather.h. A small background state machine over the shared
// WiFi session (radio_link): join, one GET, WiFi off again.
#include "weather.h"
#include "weather_reply.h"
#include "hq_config.h"
#include "radio_link.h"
#include "wifi_pass_store.h"
#include "device_mode.h"
#include <WiFi.h>
#include <string.h>

static constexpr uint32_t PERIOD_MS  = 60UL * 60 * 1000;      // after a good fetch
static constexpr uint32_t RETRY_MS   = 15UL * 60 * 1000;      // after a failed one
static constexpr uint32_t SESSION_MS = 25000;                 // cap on one WiFi session
static constexpr uint32_t STALE_MS   = 3UL * 60 * 60 * 1000;  // older -> "--"

static bool     s_joining  = false;   // a WiFi session of ours is running
static bool     s_have     = false;   // a value was ever fetched
static int32_t  s_temp     = 0;
static uint32_t s_got_ms   = 0;       // when s_temp arrived
static uint32_t s_next_ms  = 0;       // earliest next attempt (0 = first chance)
static uint32_t s_start_ms = 0;
static float    s_lat = 0, s_lon = 0; // the fix this session asks about

// config.txt + WiFi password, read once from SD and kept (re-read after a failure).
static bool     s_cfg_ok = false;
static HqConfig s_cfg;
static char     s_pw[64];

static void finish(bool ok)
{
    radio_link_end();
    s_joining = false;
    s_next_ms = millis() + (ok ? PERIOD_MS : RETRY_MS);
    if (!ok) s_cfg_ok = false;   // config.txt may have changed: read it again next time
}

// WiFi is up: one GET. Coordinates rounded to 0.1 deg (~10 km): enough for
// weather, and the exact place never leaves the watch.
static bool fetch()
{
    char url[200];
    if (!hq_config_url(&s_cfg, "/weather", url, sizeof url)) return false;
    size_t n = strlen(url);
    snprintf(url + n, sizeof url - n, "%clat=%.1f&lon=%.1f",
             strchr(url, '?') ? '&' : '?', s_lat, s_lon);
    String body;
    int code = radio_http("GET", url, nullptr, &body);
    if (code != 200) {
        Serial.printf("[weather] %s\n", radio_http_error(code).c_str());
        return false;
    }
    int32_t t;
    if (!weather_parse_reply(body.c_str(), &t)) {
        Serial.printf("[weather] bad reply '%s'\n", body.c_str());
        return false;
    }
    s_temp = t; s_have = true; s_got_ms = millis();
    Serial.printf("[weather] %ld C\n", (long)t);
    return true;
}

bool weather_tick(bool allowed, bool has_loc, float lat, float lon)
{
    uint32_t now = millis();
    if (s_joining) {
        // Screen woke up (or too slow): hand the radio back, an app may need it.
        if (!allowed || now - s_start_ms > SESSION_MS) { finish(false); return false; }
        RadioLink st = radio_link_poll();
        if (st == RadioLink::Failed) {
            Serial.printf("[weather] %s\n", radio_link_error());
            finish(false);
            return false;
        }
        if (st != RadioLink::Ready) return false;
        bool ok = fetch();
        finish(ok);
        return ok;
    }

    if (!allowed || !has_loc) return false;
    if (s_next_ms && (int32_t)(now - s_next_ms) < 0) return false;   // not due yet
    if (WiFi.getMode() != WIFI_OFF) return false;     // someone else is on WiFi
    if (device_mode_is_daily_wear()) return false;    // Notify on: don't cut the phone link hourly
    if (!s_cfg_ok) {
        if (!hq_config_load(&s_cfg) || !s_cfg.wifi[0] || !s_cfg.hq[0]) {
            s_next_ms = now + RETRY_MS;
            return false;
        }
        if (!wifi_pass_lookup(s_cfg.wifi, s_pw, sizeof s_pw)) s_pw[0] = '\0';
        s_cfg_ok = true;
    }
    s_lat = lat; s_lon = lon;
    s_start_ms = now;
    radio_link_begin(s_cfg.wifi, s_pw);
    s_joining = true;
    return false;
}

bool weather_temp_c(int32_t *out)
{
    if (!s_have || millis() - s_got_ms > STALE_MS) return false;
    *out = s_temp;
    return true;
}
