// radio_link.cpp - see radio_link.h
#include "radio_link.h"
#include "device_mode.h"
#include "radio_coexist.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "esp_bt.h"
#include <string.h>

static const uint32_t BT_WAIT_MS = 4000;
static const uint32_t JOIN_MS    = 15000;

static RadioLink   s_st        = RadioLink::Off;
static bool        s_was_daily = false;
static uint32_t    s_t0        = 0;
static char        s_ssid[33]  = "";
static char        s_pw[64]    = "";
static const char *s_err       = "";

static void wifi_off()
{
    if (WiFi.getMode() != WIFI_OFF) {
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
    }
}

void radio_link_begin(const char *ssid, const char *password)
{
    if (s_st == RadioLink::Failed) radio_link_end();
    if (s_st != RadioLink::Off) return;
    strlcpy(s_ssid, ssid, sizeof s_ssid);
    strlcpy(s_pw, password ? password : "", sizeof s_pw);
    s_err = "";
    s_was_daily = device_mode_is_daily_wear();
    if (s_was_daily) device_mode_set(DeviceMode::FieldTool);
    s_st = RadioLink::Starting;
    s_t0 = millis();
}

RadioLink radio_link_poll()
{
    switch (s_st) {
    case RadioLink::Starting:
#if !ARGUS_RADIO_COEXIST
        // WiFi.mode() hangs forever while the BT controller is up: wait for it.
        if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
            if (millis() - s_t0 >= BT_WAIT_MS) { s_err = "Bluetooth is busy"; s_st = RadioLink::Failed; }
            return s_st;
        }
#endif
        if (!WiFi.mode(WIFI_STA) || WiFi.getMode() != WIFI_MODE_STA) {
            s_err = "WiFi could not start";
            s_st = RadioLink::Failed;
            return s_st;
        }
        if (s_pw[0]) WiFi.begin(s_ssid, s_pw);
        else         WiFi.begin(s_ssid);
        s_st = RadioLink::Joining;
        s_t0 = millis();
        return s_st;

    case RadioLink::Joining:
        if (WiFi.status() == WL_CONNECTED) {
            s_st = RadioLink::Ready;
        } else if (millis() - s_t0 > JOIN_MS) {
            s_err = "can't join WiFi";
            wifi_off();
            s_st = RadioLink::Failed;
        }
        return s_st;

    case RadioLink::Ready:
        if (WiFi.status() != WL_CONNECTED) { s_err = "WiFi lost"; s_st = RadioLink::Failed; }
        return s_st;

    default:
        return s_st;
    }
}

const char *radio_link_error() { return s_err; }

bool radio_link_end()
{
    if (s_st == RadioLink::Off) return true;
    wifi_off();
    s_st = RadioLink::Off;
    if (!s_was_daily) return true;
    s_was_daily = false;
    ModeAction a = device_mode_set(DeviceMode::DailyWear);
    return a == ModeAction::StartNotifications || a == ModeAction::NoChange;
}

int radio_http(const char *method, const char *url, const char *body, String *out_body)
{
    if (s_st != RadioLink::Ready) return HTTPC_ERROR_NOT_CONNECTED;
    HTTPClient http;
    http.setConnectTimeout(5000);
    http.setTimeout(8000);

    WiFiClient        plain;
    WiFiClientSecure *tls = nullptr;
    bool ok;
    if (strncasecmp(url, "https://", 8) == 0) {
        tls = new WiFiClientSecure();
        tls->setInsecure();   // encrypted, but the certificate is NOT verified
        ok = http.begin(*tls, url);
    } else {
        ok = http.begin(plain, url);
    }
    if (!ok) { delete tls; return -1000; }

    const char *b = body ? body : "";
    int code = http.sendRequest(method, (uint8_t *)b, strlen(b));
    if (out_body && code > 0) *out_body = http.getString();
    http.end();
    delete tls;
    return code;
}

String radio_http_error(int code)
{
    if (code > 0)      return String("HTTP ") + code;
    if (code == -1000) return "bad URL";
    return HTTPClient::errorToString(code);
}