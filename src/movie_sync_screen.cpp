// movie_sync_screen.cpp - Movie Sync: what the NAS is downloading right now.
// Movie Sync on the NAS copies new films from Bitport and reports to Home HQ;
// this screen asks GET {hq}/movies/status every 5 s while it is open.
// Needs wifi, hq, token in /HttpRequests/config.txt (shared hq_config).
// WiFi goes off after 3 min without a touch; then the screen dims as usual.
#include "movie_sync_screen.h"
#include "movie_status.h"
#include "radio_link.h"
#include "hq_config.h"
#include "wifi_pass_store.h"
#include "usb_sd.h"
#include "theme.h"
#include "dot_draw.h"   // dot digits + the top arc, shared with Timer and Always On
#include <LilyGoLib.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

// From main.cpp.
void screen_return_to(lv_obj_t *scr);
void ui_keep_awake(bool on);

static const uint32_t POLL_MS = 5000;              // ask HQ this often
static const uint32_t IDLE_MS = 3 * 60 * 1000;     // WiFi off after 3 min without touches

static constexpr uint32_t C_DIGIT = 0xD0D0D0;      // big percent
static constexpr uint32_t C_LABEL = 0x9A9A9A;      // header, details
static constexpr uint32_t C_GREY  = 0x5A5A5A;      // "lost" state
static constexpr uint32_t C_OK    = 0x33CC66;      // done, hacker status
static constexpr uint32_t C_RED   = 0xD9452B;      // NAS full, errors
static constexpr int      ARC_DOT = 6;             // as on the Timer screen

// Percent raster: up to 3 dot digits, same glyphs and size as the clock.
static constexpr float PCT_PITCH = DOT_DIGIT_X[1] - DOT_DIGIT_X[0];   // digit + gap
static constexpr int   PCT_W     = 220;
static constexpr int   PCT_H     = DOT_TIME_H;
static constexpr int   PCT_Y     = 166;            // raster top on the screen

enum MsConn { MC_OFF, MC_CONNECTING, MC_LIVE };

static MsConn      s_conn = MC_OFF;
static HqConfig    s_cfg;
static char        s_pw[64];
static uint32_t    s_last_touch = 0, s_last_poll = 0, s_last_ok = 0, s_frame = 0;
static int         s_shown_age = -1;
static bool        s_have = false, s_fetch_err = false;
static MovieStatus s_ms;

static lv_obj_t   *s_screen = nullptr, *s_return = nullptr;
static lv_obj_t   *s_arc[DOT_TARC_N];
static lv_obj_t   *s_name, *s_word, *s_pct_img = nullptr, *s_pct_sign, *s_line1, *s_line2, *s_line3, *s_status;
static uint32_t   *s_pct_buf = nullptr;      // PCT_W x PCT_H ARGB8888 in PSRAM, kept
static lv_image_dsc_t s_pct_dsc;
static int         s_pct_key = -1, s_arc_lit = -1;
static uint32_t    s_arc_on = 0;

// ---- drawing ---------------------------------------------------------------------
static void set_status(const char *txt, uint32_t rgb)
{
    lv_label_set_text(s_status, txt);
    lv_obj_set_style_text_color(s_status, lv_color_hex(rgb), LV_PART_MAIN);
}

static void set_arc(int lit, uint32_t on)
{
    if (lit == s_arc_lit && on == s_arc_on) return;
    s_arc_lit = lit; s_arc_on = on;
    for (int k = 0; k < DOT_TARC_N; k++)
        lv_obj_set_style_bg_color(s_arc[k], lv_color_hex(k < lit ? on : DOT_TARC_DIM), LV_PART_MAIN);
}

// Big word instead of the number ("DONE", "NAS FULL", "NO DOWNLOADS"); "" = number.
static void show_word(const char *word, uint32_t rgb)
{
    lv_label_set_text(s_word, word);
    lv_obj_set_style_text_color(s_word, lv_color_hex(rgb), LV_PART_MAIN);
    bool number = word[0] == '\0';
    if (s_pct_img) {
        if (number) lv_obj_remove_flag(s_pct_img, LV_OBJ_FLAG_HIDDEN);
        else        lv_obj_add_flag(s_pct_img, LV_OBJ_FLAG_HIDDEN);
    }
    if (number) lv_obj_remove_flag(s_pct_sign, LV_OBJ_FLAG_HIDDEN);
    else        lv_obj_add_flag(s_pct_sign, LV_OBJ_FLAG_HIDDEN);
}

// Paint the percent as dot digits, centred in the raster, "%" right after it.
static void paint_pct(int pct, uint32_t rgb)
{
    show_word("", rgb);
    if (!s_pct_buf) {   // no PSRAM: plain text in the word label instead
        lv_label_set_text_fmt(s_word, "%d", pct);
        lv_obj_set_style_text_color(s_word, lv_color_hex(rgb), LV_PART_MAIN);
        return;
    }
    int key = (pct << 24) ^ (int)rgb;
    if (key == s_pct_key) return;
    s_pct_key = key;

    char d[4];
    int n = snprintf(d, sizeof d, "%d", pct);
    float w  = (n - 1) * PCT_PITCH + (DOT_GLYPH_COLS - 1) * DOT_CELL;   // first..last dot centre
    float x0 = (PCT_W - w) / 2;
    float y0 = (float)(DOT_ROW_Y0 - DOT_TIME_Y);                          // same margin as the clock
    uint32_t argb = 0xFF000000u | rgb;
    memset(s_pct_buf, 0, (size_t)PCT_W * PCT_H * 4u);
    for (int i = 0; i < n; i++)
        for (int row = 0; row < DOT_GLYPH_ROWS; row++)
            for (int col = 0; col < DOT_GLYPH_COLS; col++)
                if (dot_glyph_lit(d[i] - '0', col, row))
                    dot_plot_disc(s_pct_buf, PCT_W, PCT_H, x0 + i * PCT_PITCH + col * DOT_CELL,
                                  y0 + row * DOT_CELL, DOT_R, argb);
    lv_image_set_src(s_pct_img, NULL);           // drop LVGL's cached decode
    lv_image_set_src(s_pct_img, &s_pct_dsc);

    int scr_w = lv_display_get_horizontal_resolution(NULL);
    lv_obj_set_pos(s_pct_sign, (scr_w - PCT_W) / 2 + (int)(x0 + w) + 14, PCT_Y + 52);
    lv_obj_set_style_text_color(s_pct_sign, lv_color_hex(rgb), LV_PART_MAIN);
}

static void render()
{
    const MovieStatus &m = s_ms;
    char t[64];
    int lit = (m.percent * DOT_TARC_N + 50) / 100;

    if (!s_have || m.state == MOVIE_IDLE) {
        set_arc(0, DOT_TARC_CYAN);
        lv_label_set_text(s_name, "");
        show_word(s_have ? "NO DOWNLOADS" : "", C_LABEL);
        lv_label_set_text(s_line1, "");
        lv_label_set_text(s_line2, "");
        lv_label_set_text(s_line3, "");
        return;
    }

    lv_label_set_text(s_name, m.name);
    if (m.queued > 0) lv_label_set_text_fmt(s_line3, "+%d queued", m.queued);
    else              lv_label_set_text(s_line3, "");

    switch (m.state) {
    case MOVIE_COPY:
        set_arc(lit, DOT_TARC_CYAN);
        paint_pct(m.percent, C_DIGIT);
        lv_label_set_text_fmt(s_line1, "%.2f / %.2f GB", m.done_gb, m.total_gb);
        if (m.minutes_left > 0) snprintf(t, sizeof t, "%.1f MB/s   ~%d min", m.mb_per_s, m.minutes_left);
        else                    snprintf(t, sizeof t, "%.1f MB/s   <1 min", m.mb_per_s);
        lv_label_set_text(s_line2, t);
        break;
    case MOVIE_DONE:
        set_arc(DOT_TARC_N, C_OK);
        show_word("DONE", C_OK);
        lv_label_set_text_fmt(s_line1, "%.2f GB", m.total_gb);
        lv_label_set_text(s_line2, "");
        break;
    case MOVIE_NOSPACE:
        set_arc(lit, C_RED);
        show_word("NAS FULL", C_RED);
        lv_label_set_text_fmt(s_line1, "needs %.2f GB", m.total_gb - m.done_gb);
        lv_label_set_text(s_line2, "free up space on the NAS");
        break;
    default:   // MOVIE_LOST
        set_arc(lit, C_GREY);
        paint_pct(m.percent, C_GREY);
        lv_label_set_text_fmt(s_line1, "%.2f / %.2f GB", m.done_gb, m.total_gb);
        lv_label_set_text(s_line2, "NO CONTACT WITH NAS");
        break;
    }
}

// "updated 4 s ago" once a second, unless the last call failed (its error stays).
static void show_age()
{
    if (s_fetch_err || !s_have) return;
    int age = (int)((millis() - s_last_ok) / 1000);
    if (age == s_shown_age) return;
    s_shown_age = age;
    char t[32];
    snprintf(t, sizeof t, "updated %d s ago", age);
    set_status(t, C_LABEL);
}

// ---- HQ ------------------------------------------------------------------------
static void fetch()
{
    s_last_poll = millis();
    char url[200];
    if (!hq_config_url(&s_cfg, "/movies/status", url, sizeof url)) {
        s_fetch_err = true;
        set_status("config.txt: hq / token too long", C_RED);
        return;
    }
    String body;
    int code = radio_http("GET", url, nullptr, &body);
    MovieStatus m;
    if (code != 200) {
        s_fetch_err = true;
        char t[96];
        snprintf(t, sizeof t, "ACCESS DENIED\n%s", radio_http_error(code).c_str());
        set_status(t, C_RED);
    } else if (!movie_parse_status(body.c_str(), &m)) {
        s_fetch_err = true;
        set_status("HQ sent an odd reply\n(Home HQ too old?)", C_RED);
    } else {
        s_ms = m;
        s_have = true;
        s_fetch_err = false;
        s_last_ok = millis();
        s_shown_age = -1;
        render();
        show_age();
    }
}

// ---- radio session ----------------------------------------------------------------
// why = nullptr: leaving the screen, no message.
static void go_offline(const char *why, bool error)
{
    bool notif_ok = radio_link_end();
    s_conn = MC_OFF;
    ui_keep_awake(false);
    if (!why) return;
    char t[128];
    snprintf(t, sizeof t, "%s\ntap here to reconnect%s", why,
             notif_ok ? "" : "\n(notifications: turn on in shade)");
    set_status(t, error ? C_RED : C_LABEL);
}

static void connect()
{
    if (s_conn != MC_OFF) return;
    if (usb_sd_is_running()) { set_status("Unplug the USB cable first", C_RED); return; }
    if (!hq_config_load(&s_cfg) || !s_cfg.wifi[0] || !s_cfg.hq[0] || !s_cfg.token[0]) {
        set_status("config.txt needs:\nwifi, hq, token", C_RED);
        return;
    }
    if (!wifi_pass_lookup(s_cfg.wifi, s_pw, sizeof s_pw)) s_pw[0] = '\0';
    ui_keep_awake(true);
    set_status("> SILENCING BLUETOOTH...", C_OK);
    lv_refr_now(NULL);                 // show it before the blocking Bluetooth shutdown
    radio_link_begin(s_cfg.wifi, s_pw);
    s_conn       = MC_CONNECTING;
    s_frame      = 0;
    s_last_touch = millis();
}

// A moment after the screen appears, so it is drawn before the slow part.
static void connect_later(lv_timer_t *) { connect(); }

static void on_tick(lv_timer_t *)
{
    if (lv_screen_active() != s_screen) return;

    if (s_conn == MC_CONNECTING) {
        RadioLink st = radio_link_poll();
        if (st == RadioLink::Failed) {
            char t[64];
            snprintf(t, sizeof t, "ACCESS DENIED: %s", radio_link_error());
            go_offline(t, true);
            return;
        }
        if (st == RadioLink::Ready) {
            s_conn = MC_LIVE;
            set_status("> CONTACTING HQ...", C_OK);
            lv_refr_now(NULL);
            fetch();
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

    if (s_conn == MC_LIVE) {
        if (radio_link_poll() == RadioLink::Failed) { go_offline("WiFi lost", true); return; }
        if (millis() - s_last_touch > IDLE_MS)      { go_offline("radio off (idle)", false); return; }
        if (millis() - s_last_poll >= POLL_MS) fetch();
        show_age();
    }
}

// ---- events ----------------------------------------------------------------------
static void on_press(lv_event_t *) { s_last_touch = millis(); }

static void on_status_click(lv_event_t *)
{
    if (s_conn == MC_OFF) connect();
}

static void on_gesture(lv_event_t *e)
{
    if (lv_indev_get_gesture_dir(lv_event_get_indev(e)) != LV_DIR_RIGHT) return;
    if (s_conn != MC_OFF) go_offline(nullptr, false);
    screen_return_to(s_return);
}

static void on_unloaded(lv_event_t *)
{
    // Replaced by something else (e.g. the clock): never leave WiFi on.
    if (s_conn != MC_OFF) go_offline(nullptr, false);
}

// ---- building --------------------------------------------------------------------
static lv_obj_t *make_label(int y, const lv_font_t *font, uint32_t rgb)
{
    lv_obj_t *l = lv_label_create(s_screen);
    lv_obj_set_width(l, 330);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(l, font, LV_PART_MAIN);
    lv_obj_set_style_text_color(l, lv_color_hex(rgb), LV_PART_MAIN);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_label_set_text(l, "");
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
    return l;
}

static void build()
{
    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_screen, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_screen, 0, LV_PART_MAIN);
    lv_obj_clear_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_screen, on_gesture, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(s_screen, on_press, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_screen, on_unloaded, LV_EVENT_SCREEN_UNLOADED, NULL);

    for (int k = 0; k < DOT_TARC_N; k++) {
        float x, y;
        dot_tarc_xy(k, &x, &y);
        lv_obj_t *d = lv_obj_create(s_screen);
        lv_obj_remove_style_all(d);
        lv_obj_clear_flag(d, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(d, ARC_DOT, ARC_DOT);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(d, lv_color_hex(DOT_TARC_DIM), LV_PART_MAIN);
        lv_obj_set_pos(d, (int)lroundf(x) - ARC_DOT / 2, (int)lroundf(y) - ARC_DOT / 2);
        s_arc[k] = d;
    }
    s_arc_lit = -1;

    lv_obj_t *hdr = make_label(58, theme_text_font(20), C_LABEL);
    lv_obj_set_style_text_letter_space(hdr, 3, LV_PART_MAIN);
    lv_label_set_text(hdr, "MOVIE SYNC");

    s_name = make_label(100, theme_text_font(20), 0xFFFFFF);
    lv_obj_set_height(s_name, 52);                     // two lines at most
    lv_label_set_long_mode(s_name, LV_LABEL_LONG_DOT);

    if (!s_pct_buf) {
        size_t bytes = (size_t)PCT_W * PCT_H * 4u;
        s_pct_buf = (uint32_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
        if (s_pct_buf) {
            memset(&s_pct_dsc, 0, sizeof s_pct_dsc);
            s_pct_dsc.header.magic  = LV_IMAGE_HEADER_MAGIC;
            s_pct_dsc.header.cf     = LV_COLOR_FORMAT_ARGB8888;
            s_pct_dsc.header.w      = PCT_W;
            s_pct_dsc.header.h      = PCT_H;
            s_pct_dsc.header.stride = PCT_W * 4;
            s_pct_dsc.data_size     = (uint32_t)bytes;
            s_pct_dsc.data          = (const uint8_t *)s_pct_buf;
        }
    }
    if (s_pct_buf) {
        s_pct_img = lv_image_create(s_screen);
        lv_obj_align(s_pct_img, LV_ALIGN_TOP_MID, 0, PCT_Y);
    }
    s_pct_key = -1;

    s_pct_sign = lv_label_create(s_screen);
    lv_obj_set_style_text_font(s_pct_sign, theme_text_font(28), LV_PART_MAIN);
    lv_label_set_text(s_pct_sign, "%");

    s_word  = make_label(196, theme_title_font(), C_LABEL);
    s_line1 = make_label(282, theme_text_font(20), C_LABEL);
    s_line2 = make_label(312, theme_text_font(20), C_LABEL);
    s_line3 = make_label(342, theme_text_font(20), C_LABEL);

    s_status = make_label(396, theme_text_font(16), C_OK);
    lv_obj_set_style_pad_ver(s_status, 10, LV_PART_MAIN);     // bigger touch area
    lv_obj_add_flag(s_status, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_status, on_status_click, LV_EVENT_CLICKED, NULL);

    lv_timer_create(on_tick, 200, NULL);
}

void movie_sync_screen_show()
{
    if (!s_screen) build();
    lv_obj_t *from = lv_screen_active();
    if (from != s_screen) s_return = from;
    s_have = false;
    s_fetch_err = false;
    render();
    show_word("", C_LABEL);
    lv_obj_add_flag(s_pct_sign, LV_OBJ_FLAG_HIDDEN);
    if (s_pct_img) lv_obj_add_flag(s_pct_img, LV_OBJ_FLAG_HIDDEN);
    lv_scr_load(s_screen);
    set_status("> STANDBY...", C_OK);
    lv_timer_t *t = lv_timer_create(connect_later, 120, NULL);
    lv_timer_set_repeat_count(t, 1);   // one shot, LVGL deletes it afterwards
}
