#include "timer_screen.h"
#include "theme.h"
#include "alarm.h"     // alarm_play_chime_loop / alarm_stop_chime_loop
#include "haptic.h"    // haptic_timer_buzz / haptic_stop
#include "dot_draw.h"  // dot-matrix digits + timer arc, shared with the Always On face
#include <LilyGoLib.h>
#include <esp_heap_caps.h>
#include <stdio.h>
#include <string.h>

// Defined elsewhere.
void time_screen_show();
void ui_keep_awake(bool on);   // main.cpp: wakes the panel and holds it on
void ui_display_off();         // main.cpp: panel off, current screen kept

// ---- State machine --------------------------------------------------------
// Three modes plus an expired state. The setting UI (rollers + presets) is
// visible only in IDLE; the running UI (dot arc + dot countdown + PAUSE/RESET)
// takes over in RUNNING/PAUSED; on expiry the countdown turns into a red 00:00
// with a blinking arc and TIME'S UP + DISMISS on top.
//
// Look: the Always On face's - black, dot-matrix digits, the same dot arc
// along the top corners (cyan, amber in the last minute, dark grey = gone),
// thin outlined buttons instead of filled ones.

enum TimerState { TS_IDLE = 0, TS_RUNNING, TS_PAUSED, TS_EXPIRED };

static TimerState s_state = TS_IDLE;

// ---- Time math ------------------------------------------------------------
// Pause-aware: s_target_remaining_ms is what we count down from, anchored at
// s_started_at_ms. Pause snapshots the current remaining into the same
// field; resume re-anchors started_at and keeps counting from there.
static uint32_t s_total_ms              = 60 * 1000;   // default 1 min
static uint32_t s_target_remaining_ms   = 0;
static uint32_t s_started_at_ms         = 0;
static uint32_t s_last_expired_buzz_ms  = 0;
static uint32_t s_expired_at_ms         = 0;
static bool     s_expired_quiet         = false;   // rang too long, gone silent

static const uint32_t EXPIRED_BUZZ_MS  = 2500;           // one buzz pattern is ~1.7 s
static const uint32_t EXPIRED_QUIET_MS = 5 * 60 * 1000;  // as the alarm: save the battery

// ---- Palette (the Always On face's) ----------------------------------------
static constexpr uint32_t C_DIGIT   = 0xD0D0D0;   // countdown digits
static constexpr uint32_t C_PAUSED  = 0x5A5A5A;   // digits and lit arc while paused
static constexpr uint32_t C_LABEL   = 0x9A9A9A;   // titles, unit letters, hints
static constexpr uint32_t C_LINE    = 0x3A3A3A;   // thin outlines
static constexpr uint32_t C_PRESSED = 0x1A1A1A;   // button background while pressed
static constexpr uint32_t C_RED     = 0xD9452B;   // time's up
static constexpr int      ARC_DOT   = 6;          // arc dot diameter (AOD: 5, the lit panel is brighter)

// ---- Widgets --------------------------------------------------------------

static lv_obj_t *timer_screen;
static lv_obj_t *title_label;            // "TIMER", only while setting
// Idle (setting) UI
static lv_obj_t *idle_panel;
static lv_obj_t *hour_roller, *minute_roller, *second_roller;
static lv_obj_t *preset_row;
// Running / paused / expired UI
static lv_obj_t *run_panel;
static lv_obj_t *arc_dots[DOT_TARC_N];
static lv_obj_t *digits_img;             // dot-matrix countdown (PSRAM raster)
static lv_obj_t *countdown_label;        // fallback when there is no PSRAM
static lv_obj_t *paused_label;
static lv_obj_t *total_hint_label;
static uint32_t       *s_digits_buf = nullptr;   // DOT_TIME_W x DOT_TIME_H ARGB8888, ~118 KB, kept
static lv_image_dsc_t  s_digits_dsc;
static int      s_digits_key = -1;       // what the raster shows now
static int      s_arc_lit    = -1;       // what the arc shows now
static uint32_t s_arc_on     = 0, s_arc_off = 0;
// Expired overlay (transparent: the red 00:00 and arc show through)
static lv_obj_t *expired_panel;
// Bottom-row action buttons (shared across IDLE / RUNNING / PAUSED)
static lv_obj_t *start_btn, *start_btn_label;
static lv_obj_t *reset_btn;

// ---- Helpers --------------------------------------------------------------

// Compose "HH:MM:SS" (omitting the hour field when total < 1 h so a short
// 5-minute timer doesn't look like a 5-hour timer at a glance).
static void format_ms(char *buf, size_t n, uint32_t ms)
{
    uint32_t h = ms / 3600000;
    uint32_t m = (ms % 3600000) / 60000;
    uint32_t s = (ms % 60000) / 1000;
    if (h > 0)
        snprintf(buf, n, "%lu:%02lu:%02lu",
                 (unsigned long)h, (unsigned long)m, (unsigned long)s);
    else
        snprintf(buf, n, "%lu:%02lu", (unsigned long)m, (unsigned long)s);
}

// Live remaining ms; pulls from s_started_at_ms while RUNNING, otherwise
// returns whatever was snapshotted last.
static uint32_t current_remaining()
{
    if (s_state == TS_RUNNING) {
        uint32_t elapsed = millis() - s_started_at_ms;
        if (elapsed >= s_target_remaining_ms) return 0;
        return s_target_remaining_ms - elapsed;
    }
    if (s_state == TS_PAUSED) return s_target_remaining_ms;
    return 0;
}

// Arc for n dots: lit = share of the time left. In the last minute the arc
// counts that minute (n dots = 60 s) and the number is seconds.
static void arc_for(uint32_t left, uint32_t total, int n, int *lit, int *num, bool *last)
{
    *last = left < 60000;
    if (*last) {
        *num = (int)((left + 999) / 1000);
        *lit = (int)((left * (uint32_t)n + 59999) / 60000);
    } else {
        *num = (int)((left + 59999) / 60000);
        *lit = total ? (int)(((uint64_t)left * n + total - 1) / total) : 0;
    }
    if (*lit > n) *lit = n;
}

// Build "00\n01\n…\nNN" into buf for an lv_roller (alarm-screen pattern).
static void build_num_opts(char *buf, size_t bufsz, int lo, int hi)
{
    size_t pos = 0;
    buf[0] = '\0';
    for (int v = lo; v <= hi && pos < bufsz; v++) {
        int n = snprintf(buf + pos, bufsz - pos, "%02d", v);
        if (n < 0) break;
        pos += (size_t)n;
        if (v < hi && pos < bufsz - 1) buf[pos++] = '\n';
    }
    buf[pos < bufsz ? pos : bufsz - 1] = '\0';
}

// Convert ms duration → roller positions.
static void set_rollers_from_ms(uint32_t ms)
{
    uint32_t h = ms / 3600000;
    uint32_t m = (ms % 3600000) / 60000;
    uint32_t s = (ms % 60000) / 1000;
    if (h > 23) h = 23;
    if (m > 59) m = 59;
    if (s > 59) s = 59;
    lv_roller_set_selected(hour_roller,   h, LV_ANIM_OFF);
    lv_roller_set_selected(minute_roller, m, LV_ANIM_OFF);
    lv_roller_set_selected(second_roller, s, LV_ANIM_OFF);
}

static uint32_t ms_from_rollers()
{
    uint32_t h = lv_roller_get_selected(hour_roller);
    uint32_t m = lv_roller_get_selected(minute_roller);
    uint32_t s = lv_roller_get_selected(second_roller);
    return h * 3600000 + m * 60000 + s * 1000;
}

// ---- Dot drawing ------------------------------------------------------------

// Paint "AB:CD" as the Dot face's dot matrix (same glyphs, same size).
static void paint_digits(int left2, int right2, bool colon, uint32_t rgb)
{
    int key = (left2 << 24) | (right2 << 16) | (colon ? 1 << 15 : 0)
            | (rgb == C_DIGIT ? 0 : rgb == C_PAUSED ? 1 : rgb == C_RED ? 2 : 3);
    if (key == s_digits_key) return;
    s_digits_key = key;

    if (!s_digits_buf) {   // no PSRAM: plain text instead
        if (colon) lv_label_set_text_fmt(countdown_label, "%02d:%02d", left2, right2);
        else       lv_label_set_text_fmt(countdown_label, "%02d %02d", left2, right2);
        lv_obj_set_style_text_color(countdown_label, lv_color_hex(rgb), LV_PART_MAIN);
        return;
    }
    const uint32_t argb = 0xFF000000u | rgb;
    memset(s_digits_buf, 0, (size_t)DOT_TIME_W * DOT_TIME_H * 4u);
    int d[4] = { left2 / 10, left2 % 10, right2 / 10, right2 % 10 };
    for (int i = 0; i < 4; i++)
        for (int row = 0; row < DOT_GLYPH_ROWS; row++)
            for (int col = 0; col < DOT_GLYPH_COLS; col++)
                if (dot_glyph_lit(d[i], col, row))
                    dot_plot_disc(s_digits_buf, DOT_TIME_W, DOT_TIME_H,
                                  DOT_DIGIT_X[i] - DOT_TIME_X + col * DOT_CELL,
                                  (float)(DOT_ROW_Y0 - DOT_TIME_Y + row * DOT_CELL),
                                  DOT_R, argb);
    if (colon) {
        float cx = DOT_COLON_X - DOT_TIME_X;
        dot_plot_disc(s_digits_buf, DOT_TIME_W, DOT_TIME_H, cx,
                      (float)(DOT_COLON_Y0 - DOT_TIME_Y), DOT_COLON_R, argb);
        dot_plot_disc(s_digits_buf, DOT_TIME_W, DOT_TIME_H, cx,
                      (float)(DOT_COLON_Y1 - DOT_TIME_Y), DOT_COLON_R, argb);
    }
    lv_image_set_src(digits_img, NULL);          // drop LVGL's cached decode
    lv_image_set_src(digits_img, &s_digits_dsc);
}

// Light the first `lit` arc dots in `on`, the rest in `off`. Skips if unchanged.
static void set_arc(int lit, uint32_t on, uint32_t off)
{
    if (lit == s_arc_lit && on == s_arc_on && off == s_arc_off) return;
    s_arc_lit = lit; s_arc_on = on; s_arc_off = off;
    for (int k = 0; k < DOT_TARC_N; k++)
        lv_obj_set_style_bg_color(arc_dots[k], lv_color_hex(k < lit ? on : off), LV_PART_MAIN);
}

// Running / paused: arc = time left, big dot MM:SS (HH:MM with a blinking
// colon from 1 h up). Only repaints what changed, and only while the timer
// screen is showing (force: draw anyway, e.g. right before showing it).
static void update_running_ui(bool force = false)
{
    if (!force && lv_screen_active() != timer_screen) return;
    uint32_t rem    = current_remaining();
    bool     paused = s_state == TS_PAUSED;
    int lit, num; bool last;
    arc_for(rem, s_total_ms, DOT_TARC_N, &lit, &num, &last);
    uint32_t accent = last ? DOT_TARC_AMBER : DOT_TARC_CYAN;
    set_arc(lit, paused ? C_PAUSED : accent, DOT_TARC_DIM);

    uint32_t secs = (rem + 999) / 1000;   // round up: 00:00 only at the very end
    int h = (int)(secs / 3600), m = (int)((secs % 3600) / 60), s = (int)(secs % 60);
    uint32_t colour = paused ? C_PAUSED : (last ? DOT_TARC_AMBER : C_DIGIT);
    if (h > 0) paint_digits(h, m, paused || (rem % 1000) >= 500, colour);
    else       paint_digits(m, s, true, colour);
}

// Expired: red 00:00, the whole arc red - blinking while it rings, steady
// once it has gone quiet.
static void update_expired_ui()
{
    paint_digits(0, 0, true, C_RED);
    bool on = s_expired_quiet || ((millis() - s_expired_at_ms) % 1000) < 500;
    set_arc(DOT_TARC_N, on ? C_RED : DOT_TARC_DIM, DOT_TARC_DIM);
}

static void update_total_hint()
{
    // Subtle "of total" hint under the big countdown so the user can see
    // their original setting while the timer ticks.
    char total[16], hint[24];
    format_ms(total, sizeof(total), s_total_ms);
    snprintf(hint, sizeof(hint), "of %s", total);
    lv_label_set_text(total_hint_label, hint);
}

// Outlined button: black fill, thin coloured border and label.
static void style_button(lv_obj_t *btn, lv_obj_t *lbl, uint32_t rgb)
{
    lv_obj_set_style_border_color(btn, lv_color_hex(rgb), LV_PART_MAIN);
    if (lbl) lv_obj_set_style_text_color(lbl, lv_color_hex(rgb), LV_PART_MAIN);
}

static void show(lv_obj_t *o, bool on)
{
    if (on) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
    else    lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

// ---- State transitions ----------------------------------------------------

static void apply_state(TimerState st)
{
    s_state = st;

    // Container visibility per mode. The expired state keeps the run panel
    // (red 00:00 + arc) under the transparent expired overlay.
    bool run = st == TS_RUNNING || st == TS_PAUSED;
    show(title_label,      st == TS_IDLE);    // the arc takes the top otherwise
    show(idle_panel,       st == TS_IDLE);
    show(run_panel,        st != TS_IDLE);
    show(expired_panel,    st == TS_EXPIRED);
    show(paused_label,     st == TS_PAUSED);
    show(total_hint_label, run);

    // Start/Pause/Resume label + colour + reset visibility + position.
    // In IDLE the single START button stays wide and centred. In
    // RUNNING/PAUSED both buttons appear together, 120×60 each, packed
    // symmetrically about the centre and lifted to y=-50 so the tappable
    // area stays inside the bezel.
    switch (st) {
    case TS_IDLE:
        lv_obj_set_size(start_btn, 200, 60);
        lv_label_set_text(start_btn_label, "START");
        style_button(start_btn, start_btn_label, DOT_TARC_CYAN);
        lv_obj_align(start_btn, LV_ALIGN_BOTTOM_MID, 0, -20);
        show(reset_btn, false);
        show(start_btn, true);
        break;
    case TS_RUNNING:
    case TS_PAUSED:
        lv_obj_set_size(start_btn, 120, 60);
        lv_obj_set_size(reset_btn, 120, 60);
        lv_label_set_text(start_btn_label, st == TS_RUNNING ? "PAUSE" : "RESUME");
        style_button(start_btn, start_btn_label,
                     st == TS_RUNNING ? DOT_TARC_AMBER : DOT_TARC_CYAN);
        lv_obj_align(start_btn, LV_ALIGN_BOTTOM_MID, -66, -50);
        lv_obj_align(reset_btn, LV_ALIGN_BOTTOM_MID,  66, -50);
        show(reset_btn, true);
        show(start_btn, true);
        update_total_hint();
        update_running_ui(true);
        break;
    case TS_EXPIRED:
        // Hide the start/reset row entirely while the expired overlay owns
        // the screen — the DISMISS button on it is the only way out.
        show(start_btn, false);
        show(reset_btn, false);
        update_expired_ui();
        break;
    }
}

// ---- Event handlers -------------------------------------------------------

static void on_start_btn(lv_event_t *)
{
    switch (s_state) {
    case TS_IDLE: {
        uint32_t ms = ms_from_rollers();
        if (ms == 0) ms = 1000;
        s_total_ms             = ms;
        s_target_remaining_ms  = ms;
        s_started_at_ms        = millis();
        apply_state(TS_RUNNING);
        break;
    }
    case TS_RUNNING:
        // Pause — snapshot remaining into target so resume picks up cleanly.
        s_target_remaining_ms = current_remaining();
        apply_state(TS_PAUSED);
        break;
    case TS_PAUSED:
        // Resume — re-anchor the clock to now; target_remaining is the
        // snapshot from pause time, untouched.
        s_started_at_ms = millis();
        apply_state(TS_RUNNING);
        break;
    case TS_EXPIRED:
        break;          // dismissed via the overlay button instead
    }
}

static void on_reset_btn(lv_event_t *)
{
    s_target_remaining_ms = 0;
    apply_state(TS_IDLE);
}

static void on_dismiss(lv_event_t *)
{
    // Silence the chime first so the I2S task winds down before LVGL tears
    // the screen apart and reloads the idle panel.
    alarm_stop_chime_loop();
    haptic_stop();
    ui_keep_awake(false);
    s_target_remaining_ms = 0;
    apply_state(TS_IDLE);
}

static void on_preset_btn(lv_event_t *e)
{
    uint32_t seconds = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    set_rollers_from_ms(seconds * 1000);
}

// Swipe-RIGHT goes back to the TIME screen (Timer's parent in the
// navigation tree). Deliberately uses a horizontal direction — the H/M/S
// rollers consume vertical swipes for value scrolling, so any LV_DIR_TOP /
// LV_DIR_BOTTOM gesture handler would fire when the user tries to scroll
// a roller and accidentally navigate away. Other directions (up / down /
// left) are intentionally no-ops here.
static void on_gesture(lv_event_t *e)
{
    lv_indev_t *indev = lv_event_get_indev(e);
    lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir == LV_DIR_RIGHT) time_screen_show();
}

// Setting panel: the rollers move their label by hand, so LVGL does not see a
// scroll and turns a drag into a swipe (up = Apps menu). Only sideways swipes may
// leave this panel; they go on to the screen's own handlers.
static void on_idle_gesture(lv_event_t *e)
{
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_event_get_indev(e));
    if (dir == LV_DIR_LEFT || dir == LV_DIR_RIGHT)
        lv_obj_send_event(timer_screen, LV_EVENT_GESTURE, lv_event_get_param(e));
}

// Periodic tick — drives the running countdown and the expired pulse.
static void on_tick(lv_timer_t *)
{
    if (s_state == TS_RUNNING) {
        uint32_t rem = current_remaining();
        if (rem == 0) {
            s_target_remaining_ms  = 0;
            s_expired_at_ms        = millis();
            s_last_expired_buzz_ms = s_expired_at_ms;
            s_expired_quiet        = false;
            apply_state(TS_EXPIRED);
            // Force the screen to the front so the user sees the overlay
            // even if they navigated away while the timer was running —
            // same approach the alarm uses on fire.
            if (lv_screen_active() != timer_screen)
                lv_scr_load(timer_screen);
            // Borrow the alarm's doorbell-loop chime at full volume — the
            // user explicitly wants the timer to be as loud and as urgent
            // as the morning alarm, regardless of what they've set the
            // alarm volume to. The chime keeps looping until DISMISS.
            ui_keep_awake(true);         // panel on, even if it was off
            alarm_play_chime_loop(100);
            haptic_timer_buzz();
        } else {
            update_running_ui();
        }
    } else if (s_state == TS_EXPIRED && !s_expired_quiet) {
        if (millis() - s_expired_at_ms >= EXPIRED_QUIET_MS) {
            // Nobody came: go silent and dark. TIME'S UP is still there on wake.
            s_expired_quiet = true;
            update_expired_ui();         // arc steady red, no more blinking
            alarm_stop_chime_loop();
            haptic_stop();
            ui_keep_awake(false);
            ui_display_off();
        } else {
            update_expired_ui();         // blink the arc
            if (millis() - s_last_expired_buzz_ms >= EXPIRED_BUZZ_MS) {
                s_last_expired_buzz_ms = millis();
                haptic_timer_buzz();
            }
        }
    }
}

// ---- Layout helpers -------------------------------------------------------

// Outlined pill button; colours come from style_button().
static lv_obj_t *make_button(lv_obj_t *parent, const char *text,
                              lv_coord_t w, lv_coord_t h, uint32_t rgb,
                              lv_obj_t **label_out)
{
    lv_obj_t *btn = lv_obj_create(parent);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_radius(btn, h / 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(btn, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_color(btn, lv_color_hex(C_PRESSED), LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(btn, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_all(btn, 0, LV_PART_MAIN);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_28, LV_PART_MAIN);
    lv_obj_center(lbl);
    style_button(btn, lbl, rgb);
    if (label_out) *label_out = lbl;
    return btn;
}

// Preset chip — 120×68 outlined pill with a centred label in 28 pt. Tapping
// it calls on_preset_btn() with the seconds value packed into user_data.
static lv_obj_t *make_preset_chip(lv_obj_t *parent, const char *label,
                                  uint32_t seconds)
{
    lv_obj_t *chip = lv_obj_create(parent);
    lv_obj_set_size(chip, 120, 68);
    lv_obj_set_style_radius(chip, 34, LV_PART_MAIN);
    lv_obj_set_style_bg_color(chip, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_color(chip, lv_color_hex(C_PRESSED), LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(chip, lv_color_hex(C_LINE), LV_PART_MAIN);
    lv_obj_set_style_border_width(chip, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_all(chip, 0, LV_PART_MAIN);
    lv_obj_clear_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *lbl = lv_label_create(chip);
    lv_label_set_text(lbl, label);
    lv_obj_set_style_text_color(lbl, lv_color_hex(C_DIGIT), LV_PART_MAIN);
    lv_obj_set_style_text_font(lbl, theme_text_font(28), LV_PART_MAIN);
    lv_obj_center(lbl);

    lv_obj_add_event_cb(chip, on_preset_btn, LV_EVENT_CLICKED,
                        (void *)(uintptr_t)seconds);
    return chip;
}

// Roller in the Always On palette: black, thin grey frame, dim numbers, the
// chosen row white on a dark teal band.
static void style_roller(lv_obj_t *r)
{
    lv_obj_set_style_text_font(r, theme_text_font(28), LV_PART_MAIN);
    lv_obj_set_style_bg_color(r, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_text_color(r, lv_color_hex(C_PAUSED), LV_PART_MAIN);
    lv_obj_set_style_border_color(r, lv_color_hex(C_LINE), LV_PART_MAIN);
    lv_obj_set_style_border_width(r, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(r, 14, LV_PART_MAIN);
    lv_obj_set_style_bg_color(r, lv_color_hex(0x163A42), LV_PART_SELECTED);
    lv_obj_set_style_text_color(r, lv_color_white(), LV_PART_SELECTED);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_GESTURE_BUBBLE);   // a drag here is never a swipe
    lv_obj_set_ext_click_area(r, 7);                    // no dead gaps between rollers
}

// ---- Idle panel -----------------------------------------------------------
//
// Three rollers laid out as HH : MM : SS with small unit-labels above
// each one, then a grid of preset chips, then the START button.

static void build_idle_panel()
{
    idle_panel = lv_obj_create(timer_screen);
    // Tall enough to contain the preset grid (rollers at y=50..160, preset
    // grid at y=175..325).
    lv_obj_set_size(idle_panel, lv_pct(100), 360);
    lv_obj_align(idle_panel, LV_ALIGN_TOP_MID, 0, 56);
    lv_obj_set_style_bg_opa(idle_panel, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(idle_panel, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(idle_panel, 0, LV_PART_MAIN);
    lv_obj_clear_flag(idle_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(idle_panel, LV_OBJ_FLAG_GESTURE_BUBBLE);   // see on_idle_gesture
    lv_obj_add_event_cb(idle_panel, on_idle_gesture, LV_EVENT_GESTURE, NULL);

    // Roller options. Each is built once into a static buffer — lv_roller
    // copies the string at set_options time, so the buffer can be reused
    // for all three rollers and doesn't need to live past this function.
    static char opts_hr[24 * 3 + 1];   // "00\n01\n…\n23"
    static char opts_60[60 * 3 + 1];   // "00\n01\n…\n59"
    build_num_opts(opts_hr,  sizeof(opts_hr), 0, 23);
    build_num_opts(opts_60,  sizeof(opts_60), 0, 59);

    // H / M / S column headers above each roller.
    static const char *units[3] = { "H", "M", "S" };
    int xs[3] = { -110, 0, 110 };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *u = lv_label_create(idle_panel);
        lv_obj_set_style_text_color(u, lv_color_hex(C_LABEL), LV_PART_MAIN);
        lv_obj_set_style_text_font(u, theme_text_font(28), LV_PART_MAIN);
        lv_label_set_text(u, units[i]);
        lv_obj_align(u, LV_ALIGN_TOP_MID, xs[i], 6);
    }

    // Three rollers spaced symmetrically around the panel centre, anchored
    // below the H/M/S headers.
    hour_roller = lv_roller_create(idle_panel);
    lv_roller_set_options(hour_roller, opts_hr, LV_ROLLER_MODE_NORMAL);
    lv_roller_set_visible_row_count(hour_roller, 3);
    lv_obj_set_width(hour_roller, 96);
    style_roller(hour_roller);
    lv_obj_align(hour_roller, LV_ALIGN_TOP_MID, -110, 50);

    minute_roller = lv_roller_create(idle_panel);
    lv_roller_set_options(minute_roller, opts_60, LV_ROLLER_MODE_NORMAL);
    lv_roller_set_visible_row_count(minute_roller, 3);
    lv_obj_set_width(minute_roller, 96);
    style_roller(minute_roller);
    lv_obj_align(minute_roller, LV_ALIGN_TOP_MID, 0, 50);

    second_roller = lv_roller_create(idle_panel);
    lv_roller_set_options(second_roller, opts_60, LV_ROLLER_MODE_NORMAL);
    lv_roller_set_visible_row_count(second_roller, 3);
    lv_obj_set_width(second_roller, 96);
    style_roller(second_roller);
    lv_obj_align(second_roller, LV_ALIGN_TOP_MID, 110, 50);

    // Preset chip grid — 3 columns × 2 rows. With 120 px chips + 12 px
    // column gap + 8 px row gap, the grid is 384 wide and 144 tall.
    // Insertion order maps to row-major (3 per row):
    //   [1m]  [5m]  [10m]
    //   [30m] [1h]  [5h]
    preset_row = lv_obj_create(idle_panel);
    lv_obj_set_size(preset_row, 396, 150);
    lv_obj_align(preset_row, LV_ALIGN_TOP_MID, 0, 175);
    lv_obj_set_style_bg_opa(preset_row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(preset_row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(preset_row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_column(preset_row, 12, LV_PART_MAIN);
    lv_obj_set_style_pad_row(preset_row, 8, LV_PART_MAIN);
    lv_obj_clear_flag(preset_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_layout(preset_row, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(preset_row, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(preset_row, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    make_preset_chip(preset_row, "1m",   60);
    make_preset_chip(preset_row, "5m",   5  * 60);
    make_preset_chip(preset_row, "10m",  10 * 60);
    make_preset_chip(preset_row, "30m",  30 * 60);
    make_preset_chip(preset_row, "1h",   60 * 60);
    make_preset_chip(preset_row, "5h",   5  * 60 * 60);

    // Seed the rollers with the default duration so the screen always
    // opens to a usable starting value.
    set_rollers_from_ms(s_total_ms);
}

// ---- Running panel --------------------------------------------------------
//
// Full-screen, transparent. The Always On timer arc (36 dots along the top
// corners), "PAUSED" under it, the big dot-matrix countdown in the middle and
// a small "of HH:MM:SS" hint below it. Coordinates are screen coordinates.

static void build_run_panel()
{
    run_panel = lv_obj_create(timer_screen);
    lv_obj_remove_style_all(run_panel);
    lv_obj_set_size(run_panel, lv_pct(100), lv_pct(100));
    lv_obj_set_pos(run_panel, 0, 0);
    lv_obj_clear_flag(run_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(run_panel, LV_OBJ_FLAG_HIDDEN);

    for (int k = 0; k < DOT_TARC_N; k++) {
        float x, y;
        dot_tarc_xy(k, &x, &y);
        lv_obj_t *d = lv_obj_create(run_panel);
        lv_obj_remove_style_all(d);
        lv_obj_clear_flag(d, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(d, ARC_DOT, ARC_DOT);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(d, lv_color_hex(DOT_TARC_DIM), LV_PART_MAIN);
        lv_obj_set_pos(d, (int)lroundf(x) - ARC_DOT / 2, (int)lroundf(y) - ARC_DOT / 2);
        arc_dots[k] = d;
    }

    paused_label = lv_label_create(run_panel);
    lv_obj_set_style_text_color(paused_label, lv_color_hex(C_LABEL), LV_PART_MAIN);
    lv_obj_set_style_text_font(paused_label, theme_text_font(20), LV_PART_MAIN);
    lv_label_set_text(paused_label, "PAUSED");
    lv_obj_align(paused_label, LV_ALIGN_TOP_MID, 0, 132);
    lv_obj_add_flag(paused_label, LV_OBJ_FLAG_HIDDEN);

    // Dot countdown raster: same size and glyphs as the Dot face time.
    if (!s_digits_buf) {
        size_t bytes = (size_t)DOT_TIME_W * DOT_TIME_H * 4u;
        s_digits_buf = (uint32_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
        if (s_digits_buf) {
            memset(&s_digits_dsc, 0, sizeof s_digits_dsc);
            s_digits_dsc.header.magic  = LV_IMAGE_HEADER_MAGIC;
            s_digits_dsc.header.cf     = LV_COLOR_FORMAT_ARGB8888;
            s_digits_dsc.header.w      = DOT_TIME_W;
            s_digits_dsc.header.h      = DOT_TIME_H;
            s_digits_dsc.header.stride = DOT_TIME_W * 4;
            s_digits_dsc.data_size     = (uint32_t)bytes;
            s_digits_dsc.data          = (const uint8_t *)s_digits_buf;
        }
    }
    if (s_digits_buf) {
        digits_img = lv_image_create(run_panel);
        lv_obj_align(digits_img, LV_ALIGN_TOP_MID, 0, 172);
    } else {
        countdown_label = lv_label_create(run_panel);
        lv_obj_set_style_text_font(countdown_label, &font_argus_mono_48, LV_PART_MAIN);
        lv_obj_align(countdown_label, LV_ALIGN_TOP_MID, 0, 196);
    }
    s_digits_key = -1;
    s_arc_lit    = -1;

    total_hint_label = lv_label_create(run_panel);
    lv_obj_set_style_text_color(total_hint_label, lv_color_hex(C_LABEL), LV_PART_MAIN);
    lv_obj_set_style_text_font(total_hint_label, theme_text_font(20), LV_PART_MAIN);
    lv_label_set_text(total_hint_label, "");
    lv_obj_align(total_hint_label, LV_ALIGN_TOP_MID, 0, 292);
}

// ---- Expired overlay -------------------------------------------------------
//
// Transparent full-screen layer over the run panel: the red 00:00 and the
// blinking red arc show through; it adds TIME'S UP and DISMISS and swallows
// every other tap. Visible until the user taps DISMISS.

static void build_expired_panel()
{
    expired_panel = lv_obj_create(timer_screen);
    lv_obj_remove_style_all(expired_panel);
    lv_obj_set_size(expired_panel, lv_pct(100), lv_pct(100));
    lv_obj_set_pos(expired_panel, 0, 0);
    lv_obj_clear_flag(expired_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(expired_panel, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *title = lv_label_create(expired_panel);
    lv_obj_set_style_text_color(title, lv_color_hex(C_RED), LV_PART_MAIN);
    lv_obj_set_style_text_font(title, theme_title_font(), LV_PART_MAIN);
    lv_label_set_text(title, "TIME'S UP");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 292);

    lv_obj_t *dismiss = make_button(expired_panel, "DISMISS", 240, 70, C_RED, NULL);
    lv_obj_align(dismiss, LV_ALIGN_BOTTOM_MID, 0, -50);
    lv_obj_add_event_cb(dismiss, on_dismiss, LV_EVENT_CLICKED, NULL);
}

// ---- Public API -----------------------------------------------------------

void timer_screen_create()
{
    timer_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(timer_screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_border_width(timer_screen, 0, LV_PART_MAIN);
    lv_obj_clear_flag(timer_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_all(timer_screen, 0, LV_PART_MAIN);
    lv_obj_add_event_cb(timer_screen, on_gesture, LV_EVENT_GESTURE, NULL);

    // Title (setting mode only; the dot arc takes the top while counting)
    title_label = lv_label_create(timer_screen);
    lv_obj_set_style_text_color(title_label, lv_color_hex(C_LABEL), LV_PART_MAIN);
    lv_obj_set_style_text_font(title_label, theme_title_font(), LV_PART_MAIN);
    lv_label_set_text(title_label, "TIMER");
    lv_obj_align(title_label, LV_ALIGN_TOP_MID, 0, 12);

    // Build the three mode panels. Idle is visible by default; the other
    // two start hidden and get swapped in on state transitions.
    build_idle_panel();
    build_run_panel();
    build_expired_panel();

    // Bottom action row — START / PAUSE / RESUME on the left, RESET on
    // the right. Both buttons are reused across modes; apply_state()
    // controls their labels + colours + visibility.
    start_btn = make_button(timer_screen, "START", 200, 60, DOT_TARC_CYAN, &start_btn_label);
    lv_obj_align(start_btn, LV_ALIGN_BOTTOM_MID, 0, -20);
    lv_obj_add_event_cb(start_btn, on_start_btn, LV_EVENT_CLICKED, NULL);

    reset_btn = make_button(timer_screen, "RESET", 120, 60, C_LABEL, NULL);
    lv_obj_align(reset_btn, LV_ALIGN_BOTTOM_MID, 66, -50);
    lv_obj_add_event_cb(reset_btn, on_reset_btn, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(reset_btn, LV_OBJ_FLAG_HIDDEN);

    apply_state(TS_IDLE);

    // 10 Hz tick: smooth blinking colon / arc, cheap — it repaints only what
    // changed and nothing while another screen is showing.
    lv_timer_create(on_tick, 100, NULL);
}

void timer_screen_show()
{
    // If a timer's already running, drop the user back into the running
    // view rather than the setting view. Draw it first: the tick skips
    // drawing while another screen is showing.
    if (s_state == TS_RUNNING || s_state == TS_PAUSED)
        update_running_ui(true);
    else if (s_state == TS_EXPIRED)
        update_expired_ui();
    lv_scr_load(timer_screen);
}

bool timer_screen_is_active()
{
    return lv_screen_active() == timer_screen;
}

bool timer_is_running()
{
    return s_state == TS_RUNNING;
}

bool timer_arc_state(int n, int *lit, int *num, bool *last)
{
    if (s_state != TS_RUNNING || s_total_ms == 0) return false;
    arc_for(current_remaining(), s_total_ms, n, lit, num, last);
    return true;
}
