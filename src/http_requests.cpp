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

// Defined in main.cpp
void clock_screen_show();
void ui_keep_awake(bool on);

// ---- config ----------------------------------------------------------------
static const char    *RQ_FILE       = "/HttpRequests/requests.txt";
static const char    *RQ_TMP        = "/HttpRequests/requests.new";
static const int      RQ_MAX        = 16;
static const size_t   RQ_MAX_FILE   = 8192;   // biggest list we accept
static const uint32_t RQ_BT_WAIT_MS = 4000;   // time for BLE to shut down
static const uint32_t RQ_JOIN_MS    = 15000;  // WiFi association timeout
static const int      RQ_UPDATE_ROW = -1;     // row id of "Update list"

// Our own error codes (HTTPClient uses -1..-11)
static const int E_BAD_URL  = -1000;
static const int E_BAD_LIST = -1001;
static const int E_SD_WRITE = -1002;

static const lv_color_t C_OK   = lv_color_hex(0x33CC66);
static const lv_color_t C_WARN = lv_color_hex(0xFFCC00);
static const lv_color_t C_ERR  = lv_color_hex(0xE02020);
static const lv_color_t C_DIM  = lv_color_hex(0x9A9A9A);

struct HttpReq {
    char name[32];
    char method[8];
    char url[160];
    char body[128];
};

static HttpReq s_req[RQ_MAX];
static int     s_req_n = 0;
static HttpReq s_update;                 // the "Update list" pseudo-request
static char    s_ssid[33]      = "";
static char    s_pw[64]        = "";
static char    s_list_url[160] = "";

enum RqState { RQ_IDLE, RQ_WAIT_BT, RQ_JOINING };
static RqState        s_state     = RQ_IDLE;
static const HttpReq *s_cur       = nullptr;   // request being sent
static bool           s_is_update = false;
static uint32_t       s_t0        = 0;
static bool           s_was_daily = false;

static lv_obj_t   *s_screen = nullptr;
static lv_obj_t   *s_status = nullptr;
static lv_obj_t   *s_list   = nullptr;
static lv_timer_t *s_timer  = nullptr;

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

static void set_status(const char *txt, lv_color_t col)
{
    if (!s_status) return;
    lv_label_set_text(s_status, txt);
    lv_obj_set_style_text_color(s_status, col, LV_PART_MAIN);
}

// ---- file --------------------------------------------------------------------
static void load_file()
{
    s_req_n = 0;
    s_ssid[0] = '\0';
    s_list_url[0] = '\0';
    if (!instance.isCardReady() || usb_sd_is_running()) return;
    File f = SD.open(RQ_FILE, FILE_READ);
    if (!f) return;

    bool first = true;
    while (f.available() && s_req_n < RQ_MAX) {
        String line = f.readStringUntil('\n');
        if (first) {                        // Notepad may add a UTF-8 BOM
            first = false;
            if (line.startsWith("\xEF\xBB\xBF")) line.remove(0, 3);
        }
        line.trim();
        if (line.length() == 0 || line[0] == '#') continue;

        char buf[400];
        strncpy(buf, line.c_str(), sizeof buf - 1);
        buf[sizeof buf - 1] = '\0';

        // Settings: "key = value" (no '|')
        if (!strchr(buf, '|')) {
            char *eq = strchr(buf, '=');
            if (eq) {
                *eq = '\0';
                trim(buf);
                if (strcasecmp(buf, "wifi") == 0)
                    copy_field(s_ssid, sizeof s_ssid, eq + 1);
                else if (strcasecmp(buf, "list") == 0)
                    copy_field(s_list_url, sizeof s_list_url, eq + 1);
            }
            continue;
        }

        // Request: "Name | METHOD | URL | optional body"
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

    SD.remove(RQ_FILE);
    if (!SD.rename(RQ_TMP, RQ_FILE)) return E_SD_WRITE;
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
    http.end();
    delete tls;
    return code;
}

// ---- radio lifecycle -----------------------------------------------------------
// Always runs at the end: WiFi off, notifications back on if they were on.
static void finish(const char *result, lv_color_t col)
{
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);

    char txt[200];
    snprintf(txt, sizeof txt, "%s", result);
    if (s_was_daily) {
        ModeAction a = device_mode_set(DeviceMode::DailyWear);
        if (a != ModeAction::StartNotifications && a != ModeAction::NoChange)
            strncat(txt, "\n(turn notifications back on in the shade)",
                    sizeof txt - strlen(txt) - 1);
    }
    set_status(txt, col);

    s_state     = RQ_IDLE;
    s_cur       = nullptr;
    s_is_update = false;
    ui_keep_awake(false);
}

static void start(int i)
{
    if (s_state != RQ_IDLE) return;

    if (i == RQ_UPDATE_ROW) {
        if (!s_list_url[0]) return;
        copy_field(s_update.name,   sizeof s_update.name,   "Update list");
        copy_field(s_update.method, sizeof s_update.method, "GET");
        copy_field(s_update.url,    sizeof s_update.url,    s_list_url);
        s_update.body[0] = '\0';
        s_cur = &s_update;
        s_is_update = true;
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
        set_status("No 'wifi = ...' line\nin requests.txt", C_ERR);
        s_cur = nullptr;
        return;
    }
    if (!wifi_pass_lookup(s_ssid, s_pw, sizeof s_pw)) s_pw[0] = '\0';  // open network

    ui_keep_awake(true);   // no dimming while we work

    // WiFi and BLE cannot run together: pause phone notifications first.
    s_was_daily = device_mode_is_daily_wear();
    if (s_was_daily) device_mode_set(DeviceMode::FieldTool);

    char txt[96];
    snprintf(txt, sizeof txt, "%s\nswitching radio...", s_cur->name);
    set_status(txt, C_WARN);
    s_state = RQ_WAIT_BT;
    s_t0    = millis();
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
            finish("Bluetooth is busy.\nTurn off BLE detectors, retry.", C_ERR);
            return;
        }
#endif
        if (!WiFi.mode(WIFI_STA) || WiFi.getMode() != WIFI_MODE_STA) {
            finish("WiFi could not start\n(low memory? reboot)", C_ERR);
            return;
        }
        if (s_pw[0]) WiFi.begin(s_ssid, s_pw);
        else         WiFi.begin(s_ssid);
        snprintf(txt, sizeof txt, "%s\nconnecting to %s...", r.name, s_ssid);
        set_status(txt, C_WARN);
        s_state = RQ_JOINING;
        s_t0    = millis();
        return;
    }

    if (s_state == RQ_JOINING) {
        if (WiFi.status() == WL_CONNECTED) {
            snprintf(txt, sizeof txt, "%s\n%s", r.name,
                     s_is_update ? "downloading..." : "sending...");
            set_status(txt, C_WARN);
            lv_refr_now(NULL);   // show the status before the blocking call

            int  code = do_http(r, s_is_update);
            bool ok   = code >= 200 && code < 300;

            if (s_is_update && ok) {
                load_file();     // s_cur points to s_update, not into s_req: safe
                build_list();
                snprintf(txt, sizeof txt, "List updated\n%d requests", s_req_n);
            } else if (ok)
                snprintf(txt, sizeof txt, "%s\nOK %d", r.name, code);
            else if (code > 0)
                snprintf(txt, sizeof txt, "%s\nHTTP %d", r.name, code);
            else if (code == E_BAD_URL)
                snprintf(txt, sizeof txt, "%s\nbad URL", r.name);
            else if (code == E_BAD_LIST)
                snprintf(txt, sizeof txt, "%s\nnot a valid list,\nold list kept", r.name);
            else if (code == E_SD_WRITE)
                snprintf(txt, sizeof txt, "%s\nSD write failed", r.name);
            else
                snprintf(txt, sizeof txt, "%s\n%s", r.name,
                         HTTPClient::errorToString(code).c_str());
            finish(txt, ok ? C_OK : C_ERR);
        } else if (millis() - s_t0 > RQ_JOIN_MS) {
            snprintf(txt, sizeof txt, "%s\nWiFi: can't join %s", r.name, s_ssid);
            finish(txt, C_ERR);
        }
    }
}

// ---- UI ----------------------------------------------------------------------
static void on_row(lv_event_t *e) { start((int)(intptr_t)lv_event_get_user_data(e)); }

static void on_gesture(lv_event_t *e)
{
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_event_get_indev(e));
    if (dir == LV_DIR_LEFT || dir == LV_DIR_RIGHT) clock_screen_show();
}

static void make_row(const char *name, const char *tag, lv_color_t tag_col, int id)
{
    lv_obj_t *row = lv_obj_create(s_list);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_height(row, 60);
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
    if (s_req_n == 0 && !s_list_url[0]) {
        lv_obj_t *l = lv_label_create(s_list);
        lv_obj_set_width(l, LV_PCT(100));
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_font(l, theme_text_font(16), LV_PART_MAIN);
        lv_obj_set_style_text_color(l, C_DIM, LV_PART_MAIN);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_label_set_text(l, "No requests.\n\nPut a file on the SD card:\n/HttpRequests/requests.txt");
        return;
    }
    if (s_list_url[0]) make_row("Update list", "SYNC", C_WARN, RQ_UPDATE_ROW);
    for (int i = 0; i < s_req_n; i++) make_row(s_req[i].name, s_req[i].method, C_DIM, i);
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

    // Result area: "OK 200", "HTTP 404", errors...
    s_status = lv_label_create(s_screen);
    lv_obj_set_width(s_status, 330);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_status, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 60);

    s_list = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_size(s_list, 344, 330);
    lv_obj_align(s_list, LV_ALIGN_TOP_MID, 0, 140);
    lv_obj_set_style_pad_all(s_list, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_row(s_list, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(s_list, 40, LV_PART_MAIN);
    lv_obj_set_layout(s_list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_list, LV_OBJ_FLAG_GESTURE_BUBBLE);

    s_timer = lv_timer_create(on_tick, 200, NULL);
}

void http_requests_show()
{
    if (!s_screen) http_requests_create();
    if (s_state == RQ_IDLE) {          // re-read the file each time: it may have changed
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
        } else if (!SD.exists(RQ_FILE)) {
            set_status("File not found:\n/HttpRequests/requests.txt", C_ERR);
        } else {
            set_status("File found, but no 'wifi = ...' line", C_ERR);
        }
    }
    lv_scr_load(s_screen);
}

bool http_requests_is_active() { return s_screen && lv_screen_active() == s_screen; }