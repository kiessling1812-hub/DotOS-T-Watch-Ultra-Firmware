// hue_screen.cpp - Hue control through Home HQ.
// Needs in /HttpRequests/config.txt:
//   wifi  = MyHomeWiFi
//   hq    = http://192.168.178.20:8080
//   token = <WATCH_TOKEN from the server's .env>
// HQ answers GET /hue/status with lines: kind|name|label|on|bri|reachable
#include "hue_screen.h"
#include "radio_link.h"
#include "theme.h"
#include "wifi_pass_store.h"
#include "usb_sd.h"
#include <LilyGoLib.h>
#include <SD.h>
#include <string.h>
#include "http_requests.h"

// Defined elsewhere
void ui_keep_awake(bool on);
void http_requests_show();
void clock_screen_show();

static const char    *CFG_FILE = "/HttpRequests/config.txt";
static const int      HUE_MAX  = 24;
static const uint32_t IDLE_MS  = 60000;   // radio off after 1 min without touches

static const lv_color_t C_OK   = lv_color_hex(0x33CC66);
static const lv_color_t C_WARN = lv_color_hex(0xFFCC00);
static const lv_color_t C_ERR  = lv_color_hex(0xE02020);
static const lv_color_t C_DIM  = lv_color_hex(0x9A9A9A);
static const lv_color_t C_OFF  = lv_color_hex(0x555555);

struct HueItem {
    bool      is_room;
    char      name[24];    // for commands: ?room=name / ?light=name
    char      label[32];   // for the screen
    bool      on;
    bool      reachable;
    lv_obj_t *sw;
};

static HueItem s_items[HUE_MAX];
static int     s_n = 0;
static char    s_ssid[33], s_pw[64], s_hq[100], s_token[64];

enum HueState { HS_OFF, HS_CONNECTING, HS_LIVE };
static HueState s_state        = HS_OFF;
static bool     s_show_rooms   = true;
static bool     s_need_refresh = false;
static uint32_t s_last_touch   = 0;
static uint32_t s_frame        = 0;
static bool     s_back_to_list = false;   // opened from HTTP Requests (true) or the clock face

static lv_obj_t   *s_screen = nullptr, *s_status = nullptr, *s_list = nullptr;
static lv_obj_t   *s_tab_rooms = nullptr, *s_tab_lights = nullptr;
static lv_timer_t *s_timer = nullptr;

static void build_list();

// ---- helpers -------------------------------------------------------------------
static void set_status(const char *txt, lv_color_t col)
{
    lv_label_set_text(s_status, txt);
    lv_obj_set_style_text_color(s_status, col, LV_PART_MAIN);
}

static void load_config()
{
    s_ssid[0] = s_hq[0] = s_token[0] = '\0';
    File f = SD.open(CFG_FILE, FILE_READ);
    if (!f) return;
    while (f.available()) {
        String line = f.readStringUntil('\n');
        if (line.startsWith("\xEF\xBB\xBF")) line.remove(0, 3);
        line.trim();
        if (line.length() == 0 || line[0] == '#') continue;
        int eq = line.indexOf('=');
        if (eq < 0) continue;
        String k = line.substring(0, eq);  k.trim();
        String v = line.substring(eq + 1); v.trim();
        if      (k.equalsIgnoreCase("wifi"))  strlcpy(s_ssid,  v.c_str(), sizeof s_ssid);
        else if (k.equalsIgnoreCase("hq"))    strlcpy(s_hq,    v.c_str(), sizeof s_hq);
        else if (k.equalsIgnoreCase("token")) strlcpy(s_token, v.c_str(), sizeof s_token);
    }
    f.close();
    size_t n = strlen(s_hq);
    while (n && s_hq[n - 1] == '/') s_hq[--n] = '\0';   // no trailing slash
}

// "room|living|Living room|1|254|1" lines -> s_items
static void parse_status(const String &body)
{
    s_n = 0;
    int start = 0;
    while (start < (int)body.length() && s_n < HUE_MAX) {
        int end = body.indexOf('\n', start);
        if (end < 0) end = body.length();
        String line = body.substring(start, end);
        start = end + 1;
        line.trim();
        if (line.length() == 0) continue;

        char buf[128];
        strlcpy(buf, line.c_str(), sizeof buf);
        char *kind  = strtok(buf, "|");
        char *name  = strtok(nullptr, "|");
        char *label = strtok(nullptr, "|");
        char *on    = strtok(nullptr, "|");
        char *bri   = strtok(nullptr, "|");
        char *reach = strtok(nullptr, "|");
        if (!kind || !name || !label || !on || !bri || !reach) continue;

        HueItem &it = s_items[s_n];
        it.is_room   = strcmp(kind, "room") == 0;
        strlcpy(it.name,  name,  sizeof it.name);
        strlcpy(it.label, label, sizeof it.label);
        it.on        = on[0] == '1';
        it.reachable = reach[0] == '1';
        it.sw        = nullptr;
        s_n++;
    }
}

static bool fetch_status()
{
    char url[200];
    snprintf(url, sizeof url, "%s/hue/status?token=%s", s_hq, s_token);
    String body;
    int code = radio_http("GET", url, nullptr, &body);
    if (code != 200) {
        char t[96];
        snprintf(t, sizeof t, "ACCESS DENIED\n%s", radio_http_error(code).c_str());
        set_status(t, C_ERR);
        return false;
    }
    parse_status(body);
    build_list();
    return true;
}

// ---- radio session ------------------------------------------------------------
static void go_offline(const char *why)
{
    bool notif_ok = radio_link_end();
    s_state = HS_OFF;
    ui_keep_awake(false);
    for (int i = 0; i < s_n; i++)
        if (s_items[i].sw) lv_obj_add_state(s_items[i].sw, LV_STATE_DISABLED);
    char t[128];
    snprintf(t, sizeof t, "%s\ntap here to reconnect%s", why,
             notif_ok ? "" : "\n(notifications: turn on in shade)");
    set_status(t, C_DIM);
}

static void connect()
{
    if (s_state != HS_OFF) return;
    if (usb_sd_is_running()) { set_status("Unplug the USB cable first", C_ERR); return; }
    load_config();
    if (!s_ssid[0] || !s_hq[0] || !s_token[0]) {
        set_status("config.txt needs:\nwifi, hq, token", C_ERR);
        return;
    }
    if (!wifi_pass_lookup(s_ssid, s_pw, sizeof s_pw)) s_pw[0] = '\0';
    ui_keep_awake(true);
    set_status("> SILENCING BLUETOOTH...", C_OK);
    lv_refr_now(NULL);                 // show it before the blocking Bluetooth shutdown
    radio_link_begin(s_ssid, s_pw);
    s_state      = HS_CONNECTING;
    s_frame      = 0;
    s_last_touch = millis();
}

// Started a moment after the screen appears, so the tap that opened us
// is fully handled and the screen is already drawn before the slow part.
static void connect_later(lv_timer_t *) { connect(); }

static void on_tick(lv_timer_t *)
{
    if (s_state == HS_CONNECTING) {
        RadioLink st = radio_link_poll();
        if (st == RadioLink::Failed) {
            char t[64];
            snprintf(t, sizeof t, "ACCESS DENIED: %s", radio_link_error());
            go_offline(t);
            lv_obj_set_style_text_color(s_status, C_ERR, LV_PART_MAIN);
            return;
        }
        if (st == RadioLink::Ready) {
            set_status("> CONTACTING HQ...", C_OK);
            lv_refr_now(NULL);
            s_state = HS_LIVE;            // before fetch_status(): it builds the switches
            if (fetch_status()) {
                s_last_touch = millis();
                set_status("ACCESS GRANTED", C_OK);
            } else {
                String keep = lv_label_get_text(s_status);   // the error from fetch_status
                go_offline(keep.c_str());
                lv_obj_set_style_text_color(s_status, C_ERR, LV_PART_MAIN);
            }
            return;
        }
        s_frame++;
        char t[48];
        snprintf(t, sizeof t, "%s%.*s",
                 st == RadioLink::Starting ? "> SILENCING BLUETOOTH" : "> BREACHING WIFI",
                 (int)((s_frame / 2) % 4), "...");
        set_status(t, C_OK);
        return;
    }

    if (s_state == HS_LIVE) {
        if (radio_link_poll() == RadioLink::Failed) { go_offline("WiFi lost"); return; }
        if (s_need_refresh) { s_need_refresh = false; fetch_status(); }
        if (millis() - s_last_touch > IDLE_MS) go_offline("radio off (idle)");
    }
}

// ---- UI events --------------------------------------------------------------------
static void on_activity(lv_event_t *) { s_last_touch = millis(); }

static void on_switch(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    lv_obj_t *sw = (lv_obj_t *)lv_event_get_target(e);
    HueItem &it = s_items[i];
    bool want = lv_obj_has_state(sw, LV_STATE_CHECKED);
    s_last_touch = millis();

    if (s_state != HS_LIVE) {   // shouldn't happen (switches are disabled), but be safe
        if (want) lv_obj_remove_state(sw, LV_STATE_CHECKED);
        else      lv_obj_add_state(sw, LV_STATE_CHECKED);
        return;
    }

    char url[256];
    snprintf(url, sizeof url, "%s/hue/%s?%s=%s&token=%s", s_hq, want ? "on" : "off",
             it.is_room ? "room" : "light", it.name, s_token);
    set_status(want ? "> SWITCHING ON..." : "> SWITCHING OFF...", C_WARN);
    lv_refr_now(NULL);

    int code = radio_http("POST", url, nullptr, nullptr);
    if (code >= 200 && code < 300) {
        it.on = want;
        set_status("ACCESS GRANTED", C_OK);
        s_need_refresh = true;   // rooms and lights affect each other: re-read soon
    } else {
        if (want) lv_obj_remove_state(sw, LV_STATE_CHECKED);   // roll the switch back
        else      lv_obj_add_state(sw, LV_STATE_CHECKED);
        char t[96];
        snprintf(t, sizeof t, "ACCESS DENIED\n%s", radio_http_error(code).c_str());
        set_status(t, C_ERR);
    }
}

static void select_tab(bool rooms)
{
    s_show_rooms = rooms;
    lv_obj_set_style_text_color(s_tab_rooms,  rooms ? lv_color_white() : C_OFF, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_tab_lights, rooms ? C_OFF : lv_color_white(), LV_PART_MAIN);
    build_list();
}

static void on_tab(lv_event_t *e)
{
    s_last_touch = millis();
    select_tab(lv_event_get_user_data(e) != nullptr);
}

static void on_status_click(lv_event_t *)
{
    if (s_state == HS_OFF) connect();
}

static void leave()
{
    if (s_state != HS_OFF) go_offline("");
    if (s_back_to_list) http_requests_show();
    else                clock_screen_show();
}

static void on_gesture(lv_event_t *e)
{
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_event_get_indev(e));
    if (dir == LV_DIR_LEFT || dir == LV_DIR_RIGHT) leave();
}

static void on_unloaded(lv_event_t *)
{
    // Screen replaced by something else (e.g. the clock): never leave WiFi on.
    if (s_state != HS_OFF) go_offline("");
}

// ---- UI building --------------------------------------------------------------------
static void build_list()
{
    lv_obj_clean(s_list);
    int shown = 0;
    for (int i = 0; i < s_n; i++) {
        HueItem &it = s_items[i];
        it.sw = nullptr;
        if (it.is_room != s_show_rooms) continue;

        lv_obj_t *row = lv_obj_create(s_list);
        lv_obj_remove_style_all(row);
        lv_obj_set_width(row, LV_PCT(100));
        lv_obj_set_height(row, 84);
        lv_obj_set_style_bg_color(row, ARGUS_TILE, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(row, ARGUS_R_ROW, LV_PART_MAIN);
        lv_obj_set_style_pad_hor(row, 20, LV_PART_MAIN);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_GESTURE_BUBBLE);

        lv_obj_t *t = lv_label_create(row);
        lv_obj_set_width(t, 210);
        lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(t, theme_text_font(20), LV_PART_MAIN);
        lv_obj_set_style_text_color(t, it.reachable ? lv_color_white() : C_OFF, LV_PART_MAIN);
        lv_label_set_text(t, it.label);
        lv_obj_align(t, LV_ALIGN_LEFT_MID, 0, 0);

        lv_obj_t *sw = lv_switch_create(row);
        lv_obj_set_size(sw, 76, 40);
        lv_obj_align(sw, LV_ALIGN_RIGHT_MID, 0, 0);
                // track (off), track (on), knob - explicit colors, independent of the theme
        lv_obj_set_style_bg_color(sw, lv_color_hex(0x3A3A3A), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(sw, C_OK, LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_set_style_bg_color(sw, lv_color_white(), LV_PART_KNOB);
        lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, LV_PART_KNOB);
        lv_obj_set_style_bg_color(sw, lv_color_hex(0x777777), LV_PART_KNOB | LV_STATE_DISABLED);
        if (it.on) lv_obj_add_state(sw, LV_STATE_CHECKED);
        if (!it.reachable || s_state != HS_LIVE) lv_obj_add_state(sw, LV_STATE_DISABLED);
        lv_obj_add_event_cb(sw, on_switch, LV_EVENT_VALUE_CHANGED, (void *)(intptr_t)i);
        it.sw = sw;
        shown++;
    }
    if (shown == 0) {
        lv_obj_t *l = lv_label_create(s_list);
        lv_obj_set_width(l, LV_PCT(100));
        lv_obj_set_style_text_font(l, theme_text_font(16), LV_PART_MAIN);
        lv_obj_set_style_text_color(l, C_DIM, LV_PART_MAIN);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_label_set_text(l, s_n ? "Nothing here" : "");
    }
}

static lv_obj_t *make_tab(const char *txt, bool rooms)
{
    lv_obj_t *l = lv_label_create(s_screen);
    lv_obj_set_style_text_font(l, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_letter_space(l, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_all(l, 8, LV_PART_MAIN);       // bigger touch area
    lv_label_set_text(l, txt);
    lv_obj_add_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(l, on_tab, LV_EVENT_CLICKED, rooms ? (void *)1 : nullptr);
    return l;
}

void hue_screen_create()
{
    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_clear_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_screen, on_gesture, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(s_screen, on_unloaded, LV_EVENT_SCREEN_UNLOADED, NULL);

    lv_obj_t *hdr = lv_label_create(s_screen);
    lv_obj_set_style_text_font(hdr, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_color(hdr, C_DIM, LV_PART_MAIN);
    lv_obj_set_style_text_letter_space(hdr, 3, LV_PART_MAIN);
    lv_label_set_text(hdr, "HUE");
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 22);

    s_tab_rooms  = make_tab("ROOMS", true);
    s_tab_lights = make_tab("LIGHTS", false);
    lv_obj_align(s_tab_rooms,  LV_ALIGN_TOP_MID, -70, 48);
    lv_obj_align(s_tab_lights, LV_ALIGN_TOP_MID,  70, 48);

    s_status = lv_label_create(s_screen);
    lv_obj_set_width(s_status, 330);
    lv_label_set_long_mode(s_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_status, theme_text_font(16), LV_PART_MAIN);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 100);
    lv_obj_add_flag(s_status, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_status, on_status_click, LV_EVENT_CLICKED, NULL);

    s_list = lv_obj_create(s_screen);
    lv_obj_remove_style_all(s_list);
    lv_obj_set_size(s_list, 344, 320);
    lv_obj_align(s_list, LV_ALIGN_TOP_MID, 0, 160);
    lv_obj_set_style_pad_all(s_list, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_row(s_list, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(s_list, 40, LV_PART_MAIN);
    lv_obj_set_layout(s_list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(s_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(s_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(s_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(s_list, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(s_list, on_activity, LV_EVENT_SCROLL, NULL);

    s_timer = lv_timer_create(on_tick, 200, NULL);
}

void hue_screen_show()
{
    if (!s_screen) hue_screen_create();
    s_n = 0;
    select_tab(s_show_rooms);   // also clears the list
    s_back_to_list = http_requests_is_active();
    lv_scr_load(s_screen);
    set_status("> STANDBY...", C_OK);
    lv_timer_t *t = lv_timer_create(connect_later, 120, NULL);
    lv_timer_set_repeat_count(t, 1);   // one shot, LVGL deletes it afterwards
}