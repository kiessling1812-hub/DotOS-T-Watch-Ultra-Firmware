// ota_screen.cpp - firmware upload over WiFi (ArduinoOTA <- PlatformIO espota).
// Needs in /HttpRequests/config.txt:
//   wifi = MyHomeWiFi           (password comes from /Settings/wifi_passwords.txt)
//   ota  = <upload password>    (same as TWATCH_OTA_PASS on the PC)
// The screen joins WiFi, waits for an upload, shows progress; after a good
// image ArduinoOTA reboots into it. Leaving the screen turns WiFi off again.
#include "ota_screen.h"
#include "radio_link.h"
#include "hq_config.h"
#include "wifi_pass_store.h"
#include "usb_sd.h"
#include "theme.h"
#include <LilyGoLib.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include <Update.h>
#include <ArduinoOTA.h>
#include "esp_ota_ops.h"

// Defined elsewhere
void ui_keep_awake(bool on);

static bool     s_reboot   = false;   // image flashed: power-cycle on the next tick

static const char    *OTA_HOST = "twatch-ultra";
static const uint32_t IDLE_MS  = 5UL * 60 * 1000;   // no upload for 5 min -> WiFi off

static const lv_color_t C_OK   = lv_color_hex(0x33CC66);
static const lv_color_t C_WARN = lv_color_hex(0xFFCC00);
static const lv_color_t C_ERR  = lv_color_hex(0xE02020);
static const lv_color_t C_DIM  = lv_color_hex(0x9A9A9A);

enum OtaState { OS_OFF, OS_CONNECTING, OS_READY, OS_FLASHING };
static OtaState s_state    = OS_OFF;
static uint32_t s_t0       = 0;
static uint32_t s_frame    = 0;
static int      s_last_pct = -1;
static bool     s_cb_set   = false;
static char     s_pw[64];       // WiFi password
static char     s_ota_pw[33];   // upload password

static lv_obj_t   *s_screen = nullptr, *s_status = nullptr, *s_ip = nullptr;
static lv_obj_t   *s_bar = nullptr, *s_part = nullptr;
static lv_timer_t *s_timer = nullptr;

static void set_status(const char *txt, lv_color_t col)
{
    lv_label_set_text(s_status, txt);
    lv_obj_set_style_text_color(s_status, col, LV_PART_MAIN);
}

static void show_partition()
{
    const esp_partition_t *p = esp_ota_get_running_partition();
    char t[48];
    snprintf(t, sizeof t, "running from %s", p ? p->label : "?");
    lv_label_set_text(s_part, t);
}

// ---- session ------------------------------------------------------------------
static void stop_ota(const char *why, bool err)
{
    if (s_state == OS_READY || s_state == OS_FLASHING) ArduinoOTA.end();
    if (s_state != OS_OFF) radio_link_end();
    s_state = OS_OFF;
    ui_keep_awake(false);
    lv_label_set_text(s_ip, "");
    lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    char t[128];
    snprintf(t, sizeof t, "%s%stap here to start", why, why[0] ? "\n" : "");
    set_status(t, err ? C_ERR : C_DIM);
}

static void connect()
{
    if (s_state != OS_OFF) return;
    if (usb_sd_is_running()) { set_status("USB SD mode is on:\nturn it off first", C_ERR); return; }
    HqConfig c;
    if (!hq_config_load(&c) || !c.wifi[0] || !c.ota[0]) {
        set_status("config.txt needs:\nwifi, ota", C_ERR);
        return;
    }
    strlcpy(s_ota_pw, c.ota, sizeof s_ota_pw);
    if (!wifi_pass_lookup(c.wifi, s_pw, sizeof s_pw)) s_pw[0] = '\0';
    ui_keep_awake(true);
    set_status("> SILENCING BLUETOOTH...", C_OK);
    lv_refr_now(NULL);                 // show it before the blocking Bluetooth shutdown
    radio_link_begin(c.wifi, s_pw);
    s_state = OS_CONNECTING;
    s_frame = 0;
}

static void connect_later(lv_timer_t *) { connect(); }

// ---- ArduinoOTA callbacks (run inside ArduinoOTA.handle(), the upload blocks there)
static void on_ota_start()
{
    s_state    = OS_FLASHING;
    s_last_pct = -1;
    lv_bar_set_value(s_bar, 0, LV_ANIM_OFF);
    lv_obj_remove_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    set_status("> RECEIVING FIRMWARE...", C_WARN);
    lv_refr_now(NULL);
}

static void on_ota_progress(unsigned int done, unsigned int total)
{
    int pct = total ? (int)((uint64_t)done * 100 / total) : 0;
    if (pct == s_last_pct || (pct % 2 && pct != 100)) return;   // redraw every 2 %
    s_last_pct = pct;
    lv_bar_set_value(s_bar, pct, LV_ANIM_OFF);
    char t[48];
    snprintf(t, sizeof t, "> RECEIVING FIRMWARE %d%%", pct);
    set_status(t, C_WARN);
    lv_refr_now(NULL);
}

static void on_ota_end()
{
    s_reboot = true;
    lv_bar_set_value(s_bar, 100, LV_ANIM_OFF);
    set_status("FLASHED\nrebooting...", C_OK);
    lv_refr_now(NULL);                 
}

static void on_ota_error(ota_error_t e)
{
    const char *why = e == OTA_AUTH_ERROR    ? "wrong password"
                    : e == OTA_BEGIN_ERROR   ? "image too big / no slot"
                    : e == OTA_CONNECT_ERROR ? "PC unreachable (firewall?)"
                    : e == OTA_RECEIVE_ERROR ? "transfer broke off"
                    : e == OTA_END_ERROR     ? "image check failed"
                    :                          "unknown error";
    char t[96];
    snprintf(t, sizeof t, "UPLOAD FAILED\n%s\nold firmware kept", why);
    set_status(t, C_ERR);
    lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    s_state = OS_READY;                // ArduinoOTA listens again: just retry from the PC
    s_t0    = millis();
    lv_refr_now(NULL);
}

static void start_ota()
{
    WiFi.setSleep(false);              // modem sleep makes the upload crawl
    if (!s_cb_set) {
        s_cb_set = true;
        ArduinoOTA.setHostname(OTA_HOST);
        ArduinoOTA.setRebootOnSuccess(false);   // ESP.restart() resets only the CPU: the
                                                // sensors/display stay as they were -> boot loop
        ArduinoOTA.onStart(on_ota_start);
        ArduinoOTA.onProgress(on_ota_progress);
        ArduinoOTA.onEnd(on_ota_end);
        ArduinoOTA.onError(on_ota_error);
    }
    ArduinoOTA.setPassword(s_ota_pw);
    ArduinoOTA.begin();
    s_state = OS_READY;
    s_t0    = millis();
    lv_label_set_text(s_ip, WiFi.localIP().toString().c_str());
    set_status("READY FOR UPLINK\npress Upload on the PC", C_OK);
}

static void on_tick(lv_timer_t *)
{
    if (s_state == OS_CONNECTING) {
        RadioLink st = radio_link_poll();
        if (st == RadioLink::Failed) {
            char t[64];
            snprintf(t, sizeof t, "WIFI FAILED: %s", radio_link_error());
            stop_ota(t, true);
            return;
        }
        if (st == RadioLink::Ready) { start_ota(); return; }
        s_frame++;
        char t[48];
        snprintf(t, sizeof t, "%s%.*s",
                 st == RadioLink::Starting ? "> SILENCING BLUETOOTH" : "> BREACHING WIFI",
                 (int)((s_frame / 3) % 4), "...");
        set_status(t, C_OK);
        return;
    }
    if (s_state == OS_READY) {
        if (radio_link_poll() == RadioLink::Failed) { stop_ota("WiFi lost", true); return; }
        ArduinoOTA.handle();           // an upload runs to the end inside this call
        if (s_reboot) {
            delay(500);                // let "FLASHED" stay on screen for a moment
            instance.pmu.reset();      // AXP2101 restarts all rails = same as hard RST
            return;
        }
        if (s_state == OS_READY && millis() - s_t0 > IDLE_MS) stop_ota("radio off (idle)", false);
    }
}

// ---- UI events --------------------------------------------------------------------
static void on_status_click(lv_event_t *) { if (s_state == OS_OFF) connect(); }

static void on_unloaded(lv_event_t *)
{
    // Screen replaced (swipe, BOOT, auto-home): never leave WiFi on.
    if (s_state != OS_OFF) stop_ota("", false);
}

void ota_screen_create()
{
    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_clear_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_screen, on_unloaded, LV_EVENT_SCREEN_UNLOADED, NULL);

    lv_obj_t *hdr = lv_label_create(s_screen);
    lv_obj_set_style_text_font(hdr, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_color(hdr, C_DIM, LV_PART_MAIN);
    lv_obj_set_style_text_letter_space(hdr, 3, LV_PART_MAIN);
    lv_label_set_text(hdr, "FIRMWARE OTA v3");
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 22);

    s_part = lv_label_create(s_screen);
    lv_obj_set_style_text_font(s_part, theme_text_font(14), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_part, C_DIM, LV_PART_MAIN);
    lv_obj_align(s_part, LV_ALIGN_TOP_MID, 0, 54);

    s_ip = lv_label_create(s_screen);
    lv_obj_set_style_text_font(s_ip, theme_text_font(28), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_ip, lv_color_white(), LV_PART_MAIN);
    lv_label_set_text(s_ip, "");
    lv_obj_align(s_ip, LV_ALIGN_TOP_MID, 0, 110);

    s_status = lv_label_create(s_screen);
    lv_obj_set_width(s_status, 330);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_status, theme_text_font(16), LV_PART_MAIN);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 180);
    lv_obj_add_flag(s_status, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_status, on_status_click, LV_EVENT_CLICKED, NULL);

    s_bar = lv_bar_create(s_screen);
    lv_obj_set_size(s_bar, 300, 14);
    lv_bar_set_range(s_bar, 0, 100);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0x333333), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, C_OK, LV_PART_INDICATOR);
    lv_obj_align(s_bar, LV_ALIGN_TOP_MID, 0, 300);
    lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);

    s_timer = lv_timer_create(on_tick, 100, NULL);
}

void ota_screen_show()
{
    if (!s_screen) ota_screen_create();
    show_partition();
    lv_label_set_text(s_ip, "");
    lv_obj_add_flag(s_bar, LV_OBJ_FLAG_HIDDEN);
    lv_scr_load(s_screen);
    set_status("> STANDBY...", C_OK);
    lv_timer_t *t = lv_timer_create(connect_later, 120, NULL);
    lv_timer_set_repeat_count(t, 1);   // one shot, LVGL deletes it afterwards
}