// http_requests.cpp - see http_requests.h.
//
// File format (/HttpRequests/requests.txt), one item per line, '#' = comment:
//   wifi = MyHomeWiFi                     <- network to use (password comes from
//                                            /Settings/wifi_passwords.txt)
//   list = http://192.168.1.50:8000/requests.txt
//                                         <- optional: "Update list" downloads a
//                                            fresh copy of this file from here
//   PC test | GET  | http://192.168.1.50:8000/
//   Lamp on | POST | http://192.168.1.10:8123/api/webhook/lamp | {"on":true}
#include "http_requests.h"
#include "theme.h"
#include "wifi_pass_store.h"
#include "device_mode.h"
#include "radio_coexist.h"
#include "usb_sd.h"
#include <LilyGoLib.h>
#include <SD.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "esp_bt.h"
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include "hue_screen.h"
#include "sfx.h"

// Defined in main.cpp
void clock_screen_show();
void ui_keep_awake(bool on);
void clock_screen_show_and_sleep();

// ---- config ----------------------------------------------------------------
static const char    *RQ_FILE        = "/HttpRequests/requests.txt";
static const char    *RQ_TMP         = "/HttpRequests/requests.new";
static const char    *RQ_CFG         = "/HttpRequests/config.txt";   // wifi + list, never synced
static const char    *RQ_BAK         = "/HttpRequests/requests.bak"; // previous list
static const int      RQ_MAX         = 16;
static const size_t   RQ_MAX_FILE    = 8192;  // biggest list we accept
static const uint32_t RQ_BT_WAIT_MS  = 4000;  // time for BLE to shut down
static const uint32_t RQ_JOIN_MS     = 15000; // WiFi association timeout
static const int      RQ_UPDATE_ROW  = -1;    // row id of "Update list"
static const int      RQ_HUE_ROW    = -2;     // row id of "Hue"
static const int      RQ_EXT_ROW    = -3;     // request from outside (NFC)
static const uint32_t FX_FRAME_MS    = 90;    // animation speed
static const int      FX_BLINKS      = 5;     // ACCESS GRANTED/DENIED flashes
static const int      FX_HOLD_FRAMES = 15;    // verdict stays ~2 s, then closes

// Our own error codes (HTTPClient uses -1..-11)
static const int E_BAD_URL  = -1000;
static const int E_BAD_LIST = -1001;
static const int E_SD_WRITE = -1002;

static const lv_color_t C_OK       = lv_color_hex(0x33CC66);
static const lv_color_t C_ERR      = lv_color_hex(0xE02020);
static const lv_color_t C_DIM      = lv_color_hex(0x9A9A9A);
static const lv_color_t C_SYNC     = lv_color_hex(0xFFCC00);
static const lv_color_t C_RAIN     = lv_color_hex(0x0E6B2E);
static const lv_color_t C_RAIN_ERR = lv_color_hex(0x6B0E0E);

struct HttpReq {
    char name[32];
    char method[8];
    char url[160];
    char body[128];
};

static HttpReq s_req[RQ_MAX];
static int     s_req_n = 0;
static HttpReq s_update;                 // the "Update list" pseudo-request
static HttpReq s_ext;                    // request from outside (NFC)
static String  s_ext_reply;              // server text, shown in the verdict
static bool    s_return_clock = false;   // after the verdict go to the clock
static char    s_ssid[33]      = "";
static char    s_pw[64]        = "";
static char s_hq[100] = "";            // hq = http://IP:8080 (без '/' в конце)
static char s_token[64] = "";          // token = ...
static char s_requests_file[48] = "";  // requests_file = requests.txt
static bool    s_has_hq = false;   // config.txt has "hq = ..." -> show the Hue row

enum RqState { RQ_IDLE, RQ_WAIT_BT, RQ_JOINING };
static RqState        s_state     = RQ_IDLE;
static const HttpReq *s_cur       = nullptr;   // request being sent
static bool           s_is_update = false;
static bool           s_sending   = false;     // HTTP call in progress
static uint32_t       s_t0        = 0;
static bool           s_was_daily = false;

// animation state
static uint32_t s_frame = 0;
static int      s_blink = 0;   // remaining show/hide toggles of the verdict
static int      s_hold  = 0;   // frames left before the overlay closes

// hex rain
static const int RAIN_ROWS = 24;
static const int RAIN_ROW_LEN = 36;              // "XX " x 12, last space -> '\0'
static char s_rain_buf[RAIN_ROWS][RAIN_ROW_LEN];
static char s_rain_txt[RAIN_ROWS * RAIN_ROW_LEN + 8];

static lv_obj_t   *s_screen   = nullptr;
static lv_obj_t   *s_status   = nullptr;
static lv_obj_t   *s_list     = nullptr;
static lv_obj_t   *s_fx       = nullptr;   // full-screen overlay
static lv_obj_t   *s_rain     = nullptr;
static lv_obj_t   *s_box      = nullptr;
static lv_obj_t   *s_fx_title = nullptr;
static lv_obj_t   *s_fx_bar   = nullptr;
static lv_timer_t *s_timer    = nullptr;
static lv_timer_t *s_fx_timer = nullptr;

static void build_list();

// ---- small helpers -----------------------------------------------------------
static void trim(char *s)
{
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
}

static void copy_field(char *dst, size_t n, const char *src)
{
    strncpy(dst, src ? src : "", n - 1);
    dst[n - 1] = '\0';
    trim(dst);
}

// Собирает http://IP:8080/requests.txt?token=XXX.
// false — если нет hq/token или адрес не влез в буфер.
static bool build_list_url(char *dst, size_t n) {
    if (!s_hq[0] || !s_token[0]) return false;
    const char *file = s_requests_file[0] ? s_requests_file : "requests.txt";
    while (*file == '/') file++;
    int len = snprintf(dst, n, "%s/%s?token=%s", s_hq, file, s_token);
    return len > 0 && (size_t)len < n;
}

static void set_status(const char *txt, lv_color_t col)
{
    if (!s_status) return;
    lv_label_set_text(s_status, txt);
    lv_obj_set_style_text_color(s_status, col, LV_PART_MAIN);
}

// ---- full-screen hacker animation ----------------------------------------------
static void rain_fill_row(char *row)
{
    char *p = row;
    for (int i = 0; i < 12; i++)
        p += snprintf(p, RAIN_ROW_LEN - (p - row), i < 11 ? "%02X " : "%02X",
                      (unsigned)random(256));
}

static void rain_render()
{
    char *p = s_rain_txt;
    for (int i = 0; i < RAIN_ROWS; i++) {
        size_t n = strlen(s_rain_buf[i]);
        memcpy(p, s_rain_buf[i], n);
        p += n;
        *p++ = '\n';
    }
    *p = '\0';
    lv_label_set_text_static(s_rain, s_rain_txt);
    lv_obj_invalidate(s_rain);
}

static void rain_step()   // new row appears on top, everything falls down
{
    memmove(s_rain_buf[1], s_rain_buf[0], (RAIN_ROWS - 1) * RAIN_ROW_LEN);
    rain_fill_row(s_rain_buf[0]);
    rain_render();
}

static void fx_open()
{
    s_blink = 0;
    s_hold  = 0;
    for (int i = 0; i < RAIN_ROWS; i++) rain_fill_row(s_rain_buf[i]);
    rain_render();
    lv_obj_set_style_text_color(s_rain, C_RAIN, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_box, C_OK, LV_PART_MAIN);
    lv_obj_set_style_text_font(s_fx_title, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_fx_title, C_OK, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_fx_bar, C_OK, LV_PART_MAIN);
    lv_obj_clear_flag(s_fx_title, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_fx, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_fx);
}

static void fx_close()
{
    s_blink = 0;
    s_hold  = 0;
    if (s_fx) lv_obj_add_flag(s_fx, LV_OBJ_FLAG_HIDDEN);
}

// Overlay finished: close it, and leave to the clock if we were launched
// from outside (NFC) and the user is still here. If nobody touched the verdict
// the screen goes off too; a tap closes it early and leaves the clock on.
static void fx_done(bool tapped)
{
    fx_close();
    if (s_return_clock) {
        s_return_clock = false;
        if (!http_requests_is_active()) return;
        if (tapped) clock_screen_show();
        else        clock_screen_show_and_sleep();
    }
}

static void fx_verdict(bool ok, const char *result)
{
    lv_color_t col = ok ? C_OK : C_ERR;
    lv_obj_set_style_text_font(s_fx_title, &lv_font_montserrat_32, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_fx_title, col, LV_PART_MAIN);
    lv_label_set_text(s_fx_title, ok ? "ACCESS GRANTED" : "ACCESS DENIED");
    lv_obj_set_style_text_color(s_fx_bar, col, LV_PART_MAIN);
    lv_label_set_text(s_fx_bar, result);
    lv_obj_set_style_border_color(s_box, col, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_rain, ok ? C_RAIN : C_RAIN_ERR, LV_PART_MAIN);
    lv_obj_clear_flag(s_fx_title, LV_OBJ_FLAG_HIDDEN);
    s_blink = FX_BLINKS * 2;
}

// Phase line + bouncing scanner bar in the centre box.
static void render_fx()
{
    if (s_state == RQ_IDLE) return;

    const char *phase =
        s_sending              ? (s_is_update ? "DOWNLOADING INTEL" : "CONTACTING HQ") :
        s_state == RQ_WAIT_BT  ? "SILENCING BLUETOOTH" :
                                 "BREACHING WIFI";

    if (s_frame % 2 == 0) rain_step();

    char t[48];
    snprintf(t, sizeof t, "> %s%.*s", phase, (int)((s_frame / 4) % 4), "...");
    lv_label_set_text(s_fx_title, t);

    const int W = 14, B = 3;                 // bar width, block width
    int span = W - B;
    int pos  = (int)(s_frame % (2 * span));
    if (pos > span) pos = 2 * span - pos;    // bounce back and forth
    char bar[W + 3];
    bar[0] = '[';
    for (int i = 0; i < W; i++) bar[i + 1] = (i >= pos && i < pos + B) ? '#' : '.';
    bar[W + 1] = ']';
    bar[W + 2] = '\0';
    lv_label_set_text(s_fx_bar, bar);
}

static void on_fx(lv_timer_t *)
{
    if (s_state != RQ_IDLE) {          // working: animate
        s_frame++;
        render_fx();
        return;
    }
    if (s_blink > 0) {                 // finished: flash the verdict
        s_blink--;
        if (s_blink % 2) lv_obj_add_flag(s_fx_title, LV_OBJ_FLAG_HIDDEN);
        else             lv_obj_clear_flag(s_fx_title, LV_OBJ_FLAG_HIDDEN);
        if (s_blink == 0) s_hold = FX_HOLD_FRAMES;
        return;
    }
    if (s_hold > 0 && --s_hold == 0) fx_done(false);
}

static void on_fx_click(lv_event_t *)
{
    if (s_state == RQ_IDLE) fx_done(true);   // tap closes the verdict early
}

// ---- file --------------------------------------------------------------------
// config.txt: "wifi = ..." and "list = ...". Edited by hand, never overwritten.
static void load_config()
{
    s_ssid[0] = '\0';
    s_hq[0] = '\0';
    s_token[0] = '\0';
    s_requests_file[0] = '\0';
    s_has_hq = false;
    File f = SD.open(RQ_CFG, FILE_READ);
    if (!f) return;
    bool first = true;
    while (f.available()) {
        String line = f.readStringUntil('\n');
        if (first) {                        // Notepad may add a UTF-8 BOM
            first = false;
            if (line.startsWith("\xEF\xBB\xBF")) line.remove(0, 3);
        }
        line.trim();
        if (line.length() == 0 || line[0] == '#') continue;
        int eq = line.indexOf('=');
        if (eq < 0) continue;
        String key = line.substring(0, eq);
        key.trim();
        String val = line.substring(eq + 1);
        if (key.equalsIgnoreCase("wifi"))
            copy_field(s_ssid, sizeof s_ssid, val.c_str());
        else if (key.equalsIgnoreCase("hq")) {
        copy_field(s_hq, sizeof s_hq, val.c_str());
        size_t n = strlen(s_hq);
        while (n && s_hq[n - 1] == '/') s_hq[--n] = '\0';
        s_has_hq = n > 0;
        }
        else if (key.equalsIgnoreCase("token"))
        copy_field(s_token, sizeof s_token, val.c_str());
        else if (key.equalsIgnoreCase("requests_file"))
        copy_field(s_requests_file, sizeof s_requests_file, val.c_str());
        }
    f.close();
}

// requests.txt: only "Name | METHOD | URL | body" lines.
static void load_file()
{
    s_req_n = 0;
    s_ssid[0] = '\0';
    s_req_n = 0;
    s_ssid[0] = '\0';
    s_hq[0] = '\0';
    s_token[0] = '\0';
    s_requests_file[0] = '\0';
    s_has_hq = false;
    if (!instance.isCardReady() || usb_sd_is_running()) return;
    load_config();
    if (!instance.isCardReady() || usb_sd_is_running()) return;
    load_config();

    File f = SD.open(RQ_FILE, FILE_READ);
    if (!f) return;

    bool first = true;
    while (f.available() && s_req_n < RQ_MAX) {
        String line = f.readStringUntil('\n');
        if (first) {
            first = false;
            if (line.startsWith("\xEF\xBB\xBF")) line.remove(0, 3);
        }
        line.trim();
        if (line.length() == 0 || line[0] == '#') continue;

        char buf[400];
        strncpy(buf, line.c_str(), sizeof buf - 1);
        buf[sizeof buf - 1] = '\0';
        if (!strchr(buf, '|')) continue;   // settings belong in config.txt: ignore here

        char *f_name   = strtok(buf, "|");
        char *f_method = strtok(nullptr, "|");
        char *f_url    = strtok(nullptr, "|");
        char *f_body   = strtok(nullptr, "");          // rest of the line
        if (!f_name || !f_method || !f_url) continue;  // malformed line: skip

        HttpReq &r = s_req[s_req_n];
        copy_field(r.name,   sizeof r.name,   f_name);
        copy_field(r.method, sizeof r.method, f_method);
        copy_field(r.url,    sizeof r.url,    f_url);
        copy_field(r.body,   sizeof r.body,   f_body);
        for (char *m = r.method; *m; m++) *m = (char)toupper((unsigned char)*m);
        if (r.name[0] && r.url[0]) s_req_n++;
    }
    f.close();
}

// Save a downloaded list: temp file first, then replace, so a failed
// download never leaves us without a list.
static int save_list_body(HTTPClient &http)
{
    String body = http.getString();
    if (body.length() == 0 || body.length() > RQ_MAX_FILE || body.indexOf('|') < 0)
        return E_BAD_LIST;

    SD.remove(RQ_TMP);
    File f = SD.open(RQ_TMP, FILE_WRITE);
    if (!f) return E_SD_WRITE;
    size_t written = f.print(body);
    f.close();
    if (written != body.length()) { SD.remove(RQ_TMP); return E_SD_WRITE; }

    SD.remove(RQ_BAK);
    SD.rename(RQ_FILE, RQ_BAK);                 // keep the old list as a backup
    if (!SD.rename(RQ_TMP, RQ_FILE)) {
        SD.rename(RQ_BAK, RQ_FILE);             // put the old one back
        return E_SD_WRITE;
    }
    return 200;
}

// ---- HTTP (blocking, bounded by timeouts) ------------------------------------
static int do_http(const HttpReq &r, bool save_as_list)
{
    HTTPClient http;
    http.setConnectTimeout(5000);
    http.setTimeout(8000);

    WiFiClient        plain;
    WiFiClientSecure *tls = nullptr;
    bool ok;
    if (strncasecmp(r.url, "https://", 8) == 0) {
        tls = new WiFiClientSecure();
        tls->setInsecure();   // encrypted, but the server certificate is NOT verified
        ok = http.begin(*tls, r.url);
    } else {
        ok = http.begin(plain, r.url);
    }
    if (!ok) { delete tls; return E_BAD_URL; }

    int code = http.sendRequest(r.method, (uint8_t *)r.body, strlen(r.body));
    if (save_as_list && code == 200) code = save_list_body(http);
    else if (&r == &s_ext && code > 0) s_ext_reply = http.getString();
    http.end();
    delete tls;
    return code;
}

// ---- radio lifecycle -----------------------------------------------------------
// Always runs at the end: WiFi off, notifications back on, verdict on screen.
static void finish(const char *result, bool ok)
{
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);

    char txt[200];
    snprintf(txt, sizeof txt, "%s\n%s", ok ? "ACCESS GRANTED" : "ACCESS DENIED", result);
    if (s_was_daily) {
        ModeAction a = device_mode_set(DeviceMode::DailyWear);
        if (a != ModeAction::StartNotifications && a != ModeAction::NoChange)
            strncat(txt, "\n(notifications: turn on in shade)",
                    sizeof txt - strlen(txt) - 1);
    }

    s_state     = RQ_IDLE;
    s_cur       = nullptr;
    s_is_update = false;
    s_sending   = false;
    ui_keep_awake(false);

    set_status(txt, ok ? C_OK : C_ERR);   // stays above the list after the overlay
    fx_verdict(ok, result);
    sfx_play(ok ? Sfx::Granted : Sfx::Denied);
}

static void start(int i)
{
    if (s_state != RQ_IDLE) return;
    fx_close();

    if (i == RQ_UPDATE_ROW) {
        // собирает {hq}/{requests_file}?token={token} прямо в s_update.url
        if (!build_list_url(s_update.url, sizeof s_update.url)) return;
        copy_field(s_update.name,   sizeof s_update.name,   "Update list");
        copy_field(s_update.method, sizeof s_update.method, "GET");
        s_update.body[0] = '\0';
        s_cur = &s_update;
        s_is_update = true;
    } else if (i == RQ_EXT_ROW) {
        s_cur = &s_ext;
        s_is_update = false;
    } else {
        if (i < 0 || i >= s_req_n) return;
        s_cur = &s_req[i];
        s_is_update = false;
    }
    
    if (usb_sd_is_running()) {
        set_status("Unplug the USB cable first\n(SD card is shared with PC)", C_ERR);
        s_cur = nullptr;
        return;
    }
    if (!s_ssid[0]) {
        set_status("No 'wifi = ...' line\nin config.txt", C_ERR);
        s_cur = nullptr;
        return;
    }
    if (!wifi_pass_lookup(s_ssid, s_pw, sizeof s_pw)) s_pw[0] = '\0';  // open network

    ui_keep_awake(true);   // no dimming while we work

    // WiFi and BLE cannot run together: pause phone notifications first.
    s_was_daily = device_mode_is_daily_wear();
    if (s_was_daily) device_mode_set(DeviceMode::FieldTool);

    s_state   = RQ_WAIT_BT;
    s_sending = false;
    s_frame   = 0;
    s_t0      = millis();
    fx_open();
    render_fx();
}

static void on_tick(lv_timer_t *)
{
    if (s_state == RQ_IDLE || !s_cur) return;
    const HttpReq &r = *s_cur;
    char txt[128];

    if (s_state == RQ_WAIT_BT) {
#if !ARGUS_RADIO_COEXIST
        // WiFi.mode() hangs forever while the BT controller is up: wait for it.
        if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
            if (millis() - s_t0 < RQ_BT_WAIT_MS) return;
            finish("Bluetooth is busy", false);
            return;
        }
#endif
        if (!WiFi.mode(WIFI_STA) || WiFi.getMode() != WIFI_MODE_STA) {
            finish("WiFi could not start", false);
            return;
        }
        if (s_pw[0]) WiFi.begin(s_ssid, s_pw);
        else         WiFi.begin(s_ssid);
        s_state = RQ_JOINING;
        s_t0    = millis();
        return;
    }

    if (s_state == RQ_JOINING) {
        if (WiFi.status() == WL_CONNECTED) {
            s_sending = true;
            render_fx();
            lv_refr_now(NULL);   // show "CONTACTING HQ" before the blocking call

            int  code = do_http(r, s_is_update);
            bool ok   = code >= 200 && code < 300;

            if (s_is_update && ok) {
                load_file();     // s_cur points to s_update, not into s_req: safe
                build_list();
                snprintf(txt, sizeof txt, "list updated: %d", s_req_n);
            } else if (ok)
                snprintf(txt, sizeof txt, "OK %d", code);
            else if (code > 0)
                snprintf(txt, sizeof txt, "HTTP %d", code);
            else if (code == E_BAD_URL)
                snprintf(txt, sizeof txt, "bad URL");
            else if (code == E_BAD_LIST)
                snprintf(txt, sizeof txt, "bad list, old one kept");
            else if (code == E_SD_WRITE)
                snprintf(txt, sizeof txt, "SD write failed");
            else
                snprintf(txt, sizeof txt, "%s", HTTPClient::errorToString(code).c_str());
            if (s_cur == &s_ext && s_ext_reply.length()) {
                s_ext_reply.trim();
                snprintf(txt, sizeof txt, "%.60s", s_ext_reply.c_str());
            }
            finish(txt, ok);
        } else if (millis() - s_t0 > RQ_JOIN_MS) {
            snprintf(txt, sizeof txt, "can't join %s", s_ssid);
            finish(txt, false);
        }
    }
}

// ---- UI ----------------------------------------------------------------------
static void on_row(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    if (id == RQ_HUE_ROW) {
        if (s_state == RQ_IDLE) hue_screen_show();
        return;
    }
    start(id);
}

static void on_gesture(lv_event_t *e)
{
    if (s_state != RQ_IDLE) return;   // don't leave mid-request
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_event_get_indev(e));
    if (dir == LV_DIR_LEFT || dir == LV_DIR_RIGHT) clock_screen_show();
}

static void make_row(const char *name, const char *tag, lv_color_t tag_col, int id)
{
    lv_obj_t *row = lv_obj_create(s_list);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_height(row, 84);
    lv_obj_set_style_bg_color(row, ARGUS_TILE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(row, ARGUS_RAISED, LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_radius(row, ARGUS_R_ROW, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(row, 20, LV_PART_MAIN);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)id);

    lv_obj_t *t = lv_label_create(row);
    lv_obj_set_style_text_font(t, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_color(t, lv_color_white(), LV_PART_MAIN);
    lv_label_set_text(t, name);
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *m = lv_label_create(row);
    lv_obj_set_style_text_font(m, theme_text_font(16), LV_PART_MAIN);
    lv_obj_set_style_text_color(m, tag_col, LV_PART_MAIN);
    lv_label_set_text(m, tag);
    lv_obj_align(m, LV_ALIGN_RIGHT_MID, 0, 0);
}

static void build_list()
{
    lv_obj_clean(s_list);

    char list_url[160];
    bool can_update = build_list_url(list_url, sizeof list_url);

    if  (s_req_n == 0 && !can_update && !s_has_hq)  {
        lv_obj_t *l = lv_label_create(s_list);
        lv_obj_set_width(l, LV_PCT(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(l, theme_text_font(16), LV_PART_MAIN);
        lv_obj_set_style_text_color(l, C_DIM, LV_PART_MAIN);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_label_set_text(l, "No requests.\n\nPut a file on the SD card:\n/HttpRequests/requests.txt");
        return;
    }
    if (s_has_hq) make_row("Hue", "HQ", C_OK, RQ_HUE_ROW);
    if (can_update) make_row("Update list", "SYNC", C_SYNC, RQ_UPDATE_ROW);
    for (int i = 0; i < s_req_n; i++) make_row(s_req[i].name, s_req[i].method, C_DIM, i);
}

static void create_fx_layer()
{
    s_fx = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_fx);
    lv_obj_set_size(s_fx, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(s_fx, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_fx, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_clear_flag(s_fx, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_fx, LV_OBJ_FLAG_CLICKABLE);       // swallow taps
    lv_obj_add_event_cb(s_fx, on_fx_click, LV_EVENT_CLICKED, NULL);

    s_rain = lv_label_create(s_fx);
    lv_obj_set_width(s_rain, LV_PCT(100));
    lv_obj_set_style_text_font(s_rain, theme_text_font(16), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_rain, C_RAIN, LV_PART_MAIN);
    lv_obj_set_style_text_align(s_rain, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(s_rain, LV_ALIGN_TOP_MID, 0, 0);

    s_box = lv_obj_create(s_fx);
    lv_obj_remove_style_all(s_box);
    lv_obj_set_size(s_box, 360, 150);
    lv_obj_center(s_box);
    lv_obj_set_style_bg_color(s_box, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_box, LV_OPA_90, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_box, 2, LV_PART_MAIN);
    lv_obj_set_style_border_color(s_box, C_OK, LV_PART_MAIN);
    lv_obj_set_style_radius(s_box, 8, LV_PART_MAIN);
    lv_obj_clear_flag(s_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_box, LV_OBJ_FLAG_CLICKABLE);

    s_fx_title = lv_label_create(s_box);
    lv_obj_set_style_text_font(s_fx_title, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_fx_title, C_OK, LV_PART_MAIN);
    lv_obj_align(s_fx_title, LV_ALIGN_TOP_MID, 0, 30);

    s_fx_bar = lv_label_create(s_box);
    lv_obj_set_width(s_fx_bar, 330);
    lv_label_set_long_mode(s_fx_bar, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_fx_bar, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_fx_bar, C_OK, LV_PART_MAIN);
    lv_obj_set_style_text_align(s_fx_bar, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(s_fx_bar, LV_ALIGN_BOTTOM_MID, 0, -30);

    lv_obj_add_flag(s_fx, LV_OBJ_FLAG_HIDDEN);
}

void http_requests_create()
{
    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_clear_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_screen, on_gesture, LV_EVENT_GESTURE, NULL);

    lv_obj_t *hdr = lv_label_create(s_screen);
    lv_obj_set_style_text_font(hdr, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_color(hdr, C_DIM, LV_PART_MAIN);
    lv_obj_set_style_text_letter_space(hdr, 3, LV_PART_MAIN);
    lv_label_set_text(hdr, "HTTP REQUESTS");
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 26);

    // Status line (last result, errors)
    s_status = lv_label_create(s_screen);
    lv_obj_set_width(s_status, 330);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_status, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 60);

    s_list = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_size(s_list, 344, 320);
    lv_obj_align(s_list, LV_ALIGN_TOP_MID, 0, 150);
    lv_obj_set_style_pad_all(s_list, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_row(s_list, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(s_list, 40, LV_PART_MAIN);
    lv_obj_set_layout(s_list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_list, LV_OBJ_FLAG_GESTURE_BUBBLE);

    create_fx_layer();   // last, so it sits on top of everything

    s_timer    = lv_timer_create(on_tick, 200, NULL);
    s_fx_timer = lv_timer_create(on_fx, FX_FRAME_MS, NULL);
}

void http_requests_show()
{
    if (!s_screen) http_requests_create();
    if (s_state == RQ_IDLE) {          // re-read the file each time: it may have changed
        fx_close();
        load_file();
        build_list();
        if (s_ssid[0]) {
            char txt[64];
            snprintf(txt, sizeof txt, "WiFi: %s", s_ssid);
            set_status(txt, C_DIM);
        } else if (usb_sd_is_running()) {
            set_status("Unplug the USB cable\n(SD card is shared with PC)", C_ERR);
        } else if (!instance.isCardReady()) {
            set_status("SD card not ready", C_ERR);
        } else if (!SD.exists(RQ_CFG)) {
            set_status("File not found:\n/HttpRequests/config.txt", C_ERR);
        } else {
            set_status("config.txt: no 'wifi = ...' line", C_ERR);
        }
    }
    lv_scr_load(s_screen);
}

bool http_requests_is_active() { return s_screen && lv_screen_active() == s_screen; }

void http_requests_run(const char *name, const char *method, const char *url,
                       bool return_to_clock)
{
    if (!s_screen) http_requests_create();
    if (s_state != RQ_IDLE) return;          // already busy with a request
    fx_close();
    load_file();                             // wifi from config.txt, list behind the overlay
    build_list();
    copy_field(s_ext.name,   sizeof s_ext.name,   name);
    copy_field(s_ext.method, sizeof s_ext.method, method);
    copy_field(s_ext.url,    sizeof s_ext.url,    url);
    s_ext.body[0] = '\0';
    s_ext_reply = "";
    lv_scr_load(s_screen);
    start(RQ_EXT_ROW);
    // only if it really started (USB / no wifi errors stay on the list screen)
    s_return_clock = return_to_clock && s_state != RQ_IDLE;
}