// notifications_screen.cpp - see notifications_screen.h.
//
// Lists the notifications mirrored from the phone (newest first) and hosts the
// enable/disable toggle that flips the watch between Field-tool and Daily-wear
// mode. Enabling brings BLE/ANCS up; if WiFi is on, the toggle is refused with a
// "turn WiFi off" hint (the two radios cannot run together).
#include "notifications_screen.h"
#include "theme.h"
#include "device_mode.h"
#include "ancs.h"
#include "ans.h"
#include "notify/notify_center.h"
#include "settings_screen.h"
#include "music_player.h"   // quick volume slider
#include "usb_sd.h"         // quick USB-mount toggle

#include <LilyGoLib.h>

// Defined in main.cpp.
void screen_return_to(lv_obj_t *scr);
void ui_reset_dim_activity();   // restart the dim timer (public wrapper of dim_reset_activity)

// Nothing-OS palette, matching the Dot watchface: pure white, neutral greys,
// black, and a single red accent. Kept local so this shade reads like the face
// (no steel-blue/green/orange), independent of the warmer ARGUS theme tokens.
static const lv_color_t NOTHING_WHITE   = lv_color_hex(0xFFFFFF);
static const lv_color_t NOTHING_GREY    = lv_color_hex(0x9A9A9A);   // secondary text
static const lv_color_t NOTHING_RED     = lv_color_hex(0xE02020);   // destructive / warning (face red)

static lv_obj_t *screen;
static lv_obj_t *status_label;
static lv_obj_t *platform_btn;
static lv_obj_t *platform_label;
static lv_obj_t *toggle_btn;
static lv_obj_t *toggle_label;
static lv_obj_t *list_box;
static lv_timer_t *refresh_timer;
static lv_obj_t *bright_slider;
static lv_obj_t *bright_pct;
static lv_obj_t *vol_slider;           // quick media (music) volume
static lv_obj_t *vol_pct;
static lv_obj_t *usb_pill;             // USB-mount quick toggle
static lv_obj_t *usb_lbl;
static lv_obj_t *s_return = nullptr;   // screen to go back to when the shade closes

// Slide-to-confirm overlay shown before Notify is ENABLED (see on_toggle).
static lv_obj_t   *confirm_overlay = nullptr;
static lv_obj_t   *confirm_slider  = nullptr;
static lv_obj_t   *confirm_hint    = nullptr;   // "Slide to turn on  >>" inside the slider
static lv_timer_t *confirm_timer   = nullptr;   // one-shot auto-cancel

static int s_shown_count = -1;   // last rendered store count, so we rebuild lazily

static void update_status();   // forward decl (on_usb refreshes the pills)

// ---- back gesture ----------------------------------------------------------
// This screen doubles as the pull-down shade, so it closes like one: swipe up
// (or right, the usual back swipe) returns to whatever screen it was opened
// over - the watch face, the Tools grid, or any other screen.
static void on_gesture(lv_event_t *e)
{
    lv_indev_t *indev = lv_event_get_indev(e);
    lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir == LV_DIR_TOP || dir == LV_DIR_RIGHT)
        screen_return_to(s_return);
}

// ---- brightness ------------------------------------------------------------
// Same setting as Settings > Brightness (kept in sync both ways), applied live
// while dragging and saved once on release.
static void show_brightness(int level)
{
    lv_slider_set_value(bright_slider, level, LV_ANIM_OFF);
    lv_label_set_text_fmt(bright_pct, "%d%%", level * 100 / DEVICE_MAX_BRIGHTNESS_LEVEL);
}

static void on_brightness(lv_event_t *e)
{
    int level = lv_slider_get_value(bright_slider);
    bool release = lv_event_get_code(e) == LV_EVENT_RELEASED;
    settings_set_brightness(level, release);
    show_brightness(level);
}

// ---- volume (music player) -------------------------------------------------
static void show_volume(int pct)
{
    if (vol_slider) lv_slider_set_value(vol_slider, pct, LV_ANIM_OFF);
    if (vol_pct)    lv_label_set_text_fmt(vol_pct, "%d%%", pct);
}

static void on_volume(lv_event_t *)
{
    int v = lv_slider_get_value(vol_slider);
    music_player_set_volume(v);   // persists to /Settings/music.txt
    show_volume(v);
}

// ---- USB mount quick toggle ------------------------------------------------
static void on_usb(lv_event_t *)
{
    if (usb_sd_is_running()) usb_sd_stop();
    else                     usb_sd_start();   // false if no card; state reflects reality
    update_status();
}

// ---- status + toggle label -------------------------------------------------
static void update_status()
{
    const char *txt;
    lv_color_t col = ARGUS_TEXT_DIM;
    if (!device_mode_is_daily_wear()) {
        txt = "Notifications off - tap Enable";
    } else if (device_mode_platform() == NotifyPlatform::iOS ? ancs::is_connected()
                                                             : ans::is_connected()) {
        txt = "Phone connected";
        col = NOTHING_WHITE;
    } else {
        txt = "Waiting for phone to pair...";
        col = NOTHING_GREY;
    }
    lv_label_set_text(status_label, txt);
    lv_obj_set_style_text_color(status_label, col, LV_PART_MAIN);

    // ---- Bluetooth / notifications pill (active = white, like Nothing-OS) ----
    bool bt_on = device_mode_is_daily_wear();
    lv_label_set_text(toggle_label, LV_SYMBOL_BLUETOOTH "  BT");
    lv_obj_set_style_bg_color(toggle_btn, bt_on ? NOTHING_WHITE : lv_color_make(0x22, 0x22, 0x22), LV_PART_MAIN);
    lv_obj_set_style_text_color(toggle_label, bt_on ? lv_color_black() : NOTHING_GREY, LV_PART_MAIN);

    // ---- USB-mount pill ----
    bool usb_on = usb_sd_is_running();
    lv_label_set_text(usb_lbl, LV_SYMBOL_USB "  USB");
    lv_obj_set_style_bg_color(usb_pill, usb_on ? NOTHING_WHITE : lv_color_make(0x22, 0x22, 0x22), LV_PART_MAIN);
    lv_obj_set_style_text_color(usb_lbl, usb_on ? lv_color_black() : NOTHING_GREY, LV_PART_MAIN);

    // ---- Platform pill (iOS / Android); dimmed while notifications are live ----
    lv_label_set_text(platform_label,
        device_mode_platform() == NotifyPlatform::iOS ? LV_SYMBOL_HOME "  iOS"
                                                      : LV_SYMBOL_HOME "  Android");
    bool locked = device_mode_is_daily_wear();
    lv_obj_set_style_bg_color(platform_btn,
        locked ? lv_color_make(0x18, 0x18, 0x18) : lv_color_make(0x22, 0x22, 0x22),
        LV_PART_MAIN);
    lv_obj_set_style_text_color(platform_label,
        locked ? lv_color_make(0x55,0x55,0x55) : NOTHING_WHITE, LV_PART_MAIN);
}

// ---- notification list -----------------------------------------------------
const char *notify_glyph_filter(const char *in, const lv_font_t *font,
                                char *out, size_t outsz)
{
    if (!out || outsz == 0) return in ? in : "";
    if (!in || !font) { out[0] = '\0'; return out; }

    size_t oi = 0;
    for (size_t i = 0; in[i];) {
        unsigned char c = (unsigned char)in[i];
        int      nb;
        uint32_t cp;
        if      (c < 0x80)          { nb = 1; cp = c; }
        else if ((c & 0xE0) == 0xC0){ nb = 2; cp = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0){ nb = 3; cp = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0){ nb = 4; cp = c & 0x07; }
        else { i++; continue; }     // stray continuation / invalid lead byte

        bool ok = true;
        for (int k = 1; k < nb; k++) {
            unsigned char cc = (unsigned char)in[i + k];
            if ((cc & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (!ok) { i++; continue; }

        bool keep;
        if (cp == '\n' || cp == '\r' || cp == '\t' || cp == ' ') {
            keep = true;
        } else {
            lv_font_glyph_dsc_t d;
            keep = lv_font_get_glyph_dsc(font, &d, cp, 0);
        }
        if (keep) {
            if (oi + (size_t)nb >= outsz) break;   // keep room for the terminator
            for (int k = 0; k < nb; k++) out[oi++] = in[i + k];
        }
        i += nb;
    }
    out[oi] = '\0';
    return out;
}

void notifications_add_card(lv_obj_t *parent, const notify::Notification *n)
{
    char safe[notify::kBodyLen];   // scratch for glyph-filtered text (body is largest)
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_set_width(card, LV_PCT(100));
    lv_obj_set_height(card, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, lv_color_make(0x14, 0x14, 0x14), LV_PART_MAIN);
    lv_obj_set_style_border_color(card, lv_color_make(0x33, 0x33, 0x33), LV_PART_MAIN);
    lv_obj_set_style_border_width(card, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(card, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_all(card, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_row(card, 2, LV_PART_MAIN);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_layout(card, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);

    if (n->app[0]) {
        lv_obj_t *app = lv_label_create(card);
        lv_obj_set_style_text_font(app, theme_text_font(14), LV_PART_MAIN);
        lv_obj_set_style_text_color(app, NOTHING_GREY, LV_PART_MAIN);
        lv_label_set_text(app, notify_glyph_filter(n->app, theme_text_font(14), safe, sizeof safe));
    }
    if (n->title[0]) {
        lv_obj_t *title = lv_label_create(card);
        lv_obj_set_style_text_font(title, theme_text_font(16), LV_PART_MAIN);
        lv_obj_set_style_text_color(title, NOTHING_WHITE, LV_PART_MAIN);
        lv_label_set_text(title, notify_glyph_filter(n->title, theme_text_font(16), safe, sizeof safe));
    }
    if (n->body[0]) {
        lv_obj_t *body = lv_label_create(card);
        lv_obj_set_style_text_font(body, theme_text_font(14), LV_PART_MAIN);
        lv_obj_set_style_text_color(body, NOTHING_GREY, LV_PART_MAIN);
        lv_obj_set_width(body, LV_PCT(100));
        lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
        lv_label_set_text(body, notify_glyph_filter(n->body, theme_text_font(14), safe, sizeof safe));
    }
}

static void rebuild_list()
{
    lv_obj_clean(list_box);
    int n = notify::center().count();
    if (n == 0) {
        lv_obj_t *ph = lv_label_create(list_box);
        lv_obj_set_style_text_color(ph, NOTHING_GREY, LV_PART_MAIN);
        lv_obj_set_style_text_font(ph, theme_text_font(16), LV_PART_MAIN);
        lv_label_set_text(ph, device_mode_is_daily_wear()
                              ? "No notifications yet"
                              : "Enable to mirror phone notifications");
        lv_obj_add_flag(ph, LV_OBJ_FLAG_FLOATING);
        lv_obj_center(ph);
    } else {
        for (int i = 0; i < n; i++) {
            const notify::Notification *item = notify::center().get(i);
            if (item) notifications_add_card(list_box, item);
        }
    }
    s_shown_count = n;
}

// ---- clear -----------------------------------------------------------------
static void on_clear(lv_event_t *)
{
    // Dismiss on the phone too (iOS/ANCS supports it), then clear locally. Grab
    // the uids first since clearing invalidates the store indices.
    if (device_mode_platform() == NotifyPlatform::iOS && ancs::is_connected()) {
        uint32_t uids[notify::kStoreCapacity];
        int m = 0;
        for (int i = 0; i < notify::center().count() && m < notify::kStoreCapacity; i++) {
            const notify::Notification *it = notify::center().get(i);
            if (it) uids[m++] = it->uid;
        }
        for (int i = 0; i < m; i++) ancs::dismiss(uids[i]);
    }
    notify::clear_all();
    rebuild_list();
}

// ---- platform picker -------------------------------------------------------
static void on_platform(lv_event_t *)
{
    if (device_mode_is_daily_wear()) return;   // locked while notifications live
    device_mode_set_platform(device_mode_platform() == NotifyPlatform::iOS
                                 ? NotifyPlatform::Android
                                 : NotifyPlatform::iOS);
    update_status();
}

// ---- toggle ----------------------------------------------------------------
// Turning Notify ON keeps the BT controller up until the next reboot (the stack
// is pinned), which blocks light sleep and drains the battery ~5x faster. So
// enabling needs a deliberate slide-to-confirm; turning it OFF stays one tap.

// The actual enable, run only when the confirm slide completes.
static void notify_enable_confirmed()
{
    ModeAction acted = device_mode_set(DeviceMode::DailyWear);
    if (acted == ModeAction::BlockedWifiActive) {
        lv_label_set_text(status_label, "Turn WiFi off first - radios can't share");
        lv_obj_set_style_text_color(status_label, NOTHING_RED, LV_PART_MAIN);
    } else {
        update_status();
    }
    rebuild_list();
}

// Hide the overlay and disarm it: slider back to 0, timer stopped. Safe to call
// any time (also when already hidden), so every exit path can just call it.
static void confirm_hide()
{
    if (!confirm_overlay) return;
    lv_obj_add_flag(confirm_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_slider_set_value(confirm_slider, 0, LV_ANIM_OFF);
    lv_obj_set_style_text_opa(confirm_hint, LV_OPA_COVER, LV_PART_MAIN);
    lv_timer_pause(confirm_timer);
}

static void confirm_show()
{
    lv_slider_set_value(confirm_slider, 0, LV_ANIM_OFF);
    lv_obj_set_style_text_opa(confirm_hint, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_clear_flag(confirm_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(confirm_overlay);
    lv_timer_reset(confirm_timer);
    lv_timer_resume(confirm_timer);
    ui_reset_dim_activity();
}

static void on_confirm_timeout(lv_timer_t *)
{
    confirm_hide();   // nothing enabled
}

static void on_confirm_slider(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    int v = lv_slider_get_value(confirm_slider);

    if (code == LV_EVENT_PRESSING || code == LV_EVENT_VALUE_CHANGED) {
        // Visuals only - never confirm here. Keep the screen awake and the
        // auto-cancel from firing mid-drag.
        lv_timer_reset(confirm_timer);
        ui_reset_dim_activity();
        lv_obj_set_style_text_opa(confirm_hint, (lv_opa_t)(255 - v * 2), LV_PART_MAIN);
    } else if (code == LV_EVENT_RELEASED) {
        if (v >= 95) {
            confirm_hide();
            notify_enable_confirmed();
        } else {
            lv_slider_set_value(confirm_slider, 0, LV_ANIM_ON);   // snap back, no confirm
            lv_obj_set_style_text_opa(confirm_hint, LV_OPA_COVER, LV_PART_MAIN);
            lv_timer_reset(confirm_timer);
        }
    }
}

static void on_confirm_cancel(lv_event_t *) { confirm_hide(); }

// Leaving the shade by any route (BOOT back, swipe, another screen) disarms it.
static void on_screen_unload(lv_event_t *) { confirm_hide(); }

static void on_toggle(lv_event_t *)
{
    if (device_mode_is_daily_wear()) {
        device_mode_set(DeviceMode::FieldTool);   // OFF: immediate, no confirmation
        update_status();
        rebuild_list();
        return;
    }
    confirm_show();   // ON: only after the slide completes
}

static void build_confirm_overlay()
{
    confirm_overlay = lv_obj_create(screen);
    lv_obj_remove_style_all(confirm_overlay);
    lv_obj_set_size(confirm_overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(confirm_overlay, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(confirm_overlay, (lv_opa_t)217, LV_PART_MAIN);   // ~85%
    lv_obj_add_flag(confirm_overlay, LV_OBJ_FLAG_CLICKABLE);   // swallow taps meant for the shade
    lv_obj_clear_flag(confirm_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(confirm_overlay, LV_OBJ_FLAG_GESTURE_BUBBLE);   // no shade "close" swipe

    lv_obj_t *title = lv_label_create(confirm_overlay);
    lv_obj_set_style_text_font(title, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_color(title, NOTHING_WHITE, LV_PART_MAIN);
    lv_label_set_text(title, "Turn on Bluetooth?");
    lv_obj_align(title, LV_ALIGN_CENTER, 0, -110);

    lv_obj_t *text = lv_label_create(confirm_overlay);
    lv_obj_set_width(text, 320);
    lv_label_set_long_mode(text, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(text, theme_text_font(16), LV_PART_MAIN);
    lv_obj_set_style_text_color(text, NOTHING_GREY, LV_PART_MAIN);
    lv_obj_set_style_text_align(text, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_label_set_text(text, "Notifications keep Bluetooth on until the next reboot. "
                            "Battery drains about 5x faster.");
    lv_obj_align(text, LV_ALIGN_CENTER, 0, -50);

    confirm_slider = lv_slider_create(confirm_overlay);
    lv_obj_set_size(confirm_slider, 320, 44);
    lv_obj_align(confirm_slider, LV_ALIGN_CENTER, 0, 30);
    lv_slider_set_range(confirm_slider, 0, 100);
    lv_obj_set_style_radius(confirm_slider, 22, LV_PART_MAIN);
    lv_obj_set_style_radius(confirm_slider, 22, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(confirm_slider, lv_color_make(0x22, 0x22, 0x22), LV_PART_MAIN);
    lv_obj_set_style_bg_color(confirm_slider, NOTHING_RED, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(confirm_slider, NOTHING_WHITE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(confirm_slider, 4, LV_PART_KNOB);
    lv_obj_set_style_anim_duration(confirm_slider, 200, LV_PART_MAIN);   // snap-back speed
    // Only a drag that starts ON the knob counts. Without this a plain tap near
    // the right end jumps the value to ~100 and would confirm on release.
    lv_obj_add_flag(confirm_slider, LV_OBJ_FLAG_ADV_HITTEST);
    lv_obj_set_ext_click_area(confirm_slider, 12);
    lv_obj_clear_flag(confirm_slider, LV_OBJ_FLAG_GESTURE_BUBBLE);   // drag != shade swipe
    lv_obj_add_event_cb(confirm_slider, on_confirm_slider, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(confirm_slider, on_confirm_slider, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(confirm_slider, on_confirm_slider, LV_EVENT_RELEASED, NULL);

    confirm_hint = lv_label_create(confirm_slider);
    lv_obj_set_style_text_font(confirm_hint, theme_text_font(16), LV_PART_MAIN);
    lv_obj_set_style_text_color(confirm_hint, NOTHING_GREY, LV_PART_MAIN);
    lv_label_set_text(confirm_hint, "Slide to turn on  >>");
    lv_obj_center(confirm_hint);

    lv_obj_t *cancel = lv_obj_create(confirm_overlay);
    lv_obj_remove_style_all(cancel);
    lv_obj_set_size(cancel, 140, 44);
    lv_obj_align(cancel, LV_ALIGN_CENTER, 0, 100);
    lv_obj_add_flag(cancel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(cancel, on_confirm_cancel, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cancel_lbl = lv_label_create(cancel);
    lv_obj_set_style_text_font(cancel_lbl, theme_text_font(16), LV_PART_MAIN);
    lv_obj_set_style_text_color(cancel_lbl, NOTHING_GREY, LV_PART_MAIN);
    lv_label_set_text(cancel_lbl, "Cancel");
    lv_obj_center(cancel_lbl);

    confirm_timer = lv_timer_create(on_confirm_timeout, 6000, NULL);
    lv_timer_pause(confirm_timer);
    lv_obj_add_flag(confirm_overlay, LV_OBJ_FLAG_HIDDEN);
}

// ---- refresh timer ---------------------------------------------------------
static void on_refresh(lv_timer_t *)
{
    if (lv_screen_active() != screen) return;   // only when visible
    update_status();
    if (notify::center().count() != s_shown_count) rebuild_list();
}

// ---- build -----------------------------------------------------------------
void notifications_screen_create()
{
    screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    // ---- Quick settings: brightness + volume sliders (top of the shade) ----
    lv_obj_t *bsym = lv_label_create(screen);
    lv_obj_set_style_text_font(bsym, theme_text_font(16), LV_PART_MAIN);
    lv_obj_set_style_text_color(bsym, NOTHING_GREY, LV_PART_MAIN);
    lv_label_set_text(bsym, LV_SYMBOL_EYE_OPEN);
    lv_obj_align(bsym, LV_ALIGN_TOP_LEFT, 32, 52);

    bright_slider = lv_slider_create(screen);
    lv_obj_set_size(bright_slider, 230, 20);
    lv_obj_align(bright_slider, LV_ALIGN_TOP_MID, -6, 52);
    lv_slider_set_range(bright_slider, 1, DEVICE_MAX_BRIGHTNESS_LEVEL);
    lv_obj_set_style_bg_color(bright_slider, lv_color_make(0x33, 0x33, 0x33), LV_PART_MAIN);
    lv_obj_set_style_bg_color(bright_slider, lv_color_white(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(bright_slider, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_pad_all(bright_slider, 5, LV_PART_KNOB);
    lv_obj_clear_flag(bright_slider, LV_OBJ_FLAG_GESTURE_BUBBLE);   // drag != back swipe
    lv_obj_add_event_cb(bright_slider, on_brightness, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(bright_slider, on_brightness, LV_EVENT_RELEASED, NULL);

    bright_pct = lv_label_create(screen);
    lv_obj_set_style_text_font(bright_pct, theme_text_font(14), LV_PART_MAIN);
    lv_obj_set_style_text_color(bright_pct, NOTHING_WHITE, LV_PART_MAIN);
    lv_obj_align(bright_pct, LV_ALIGN_TOP_RIGHT, -20, 54);

    lv_obj_t *vsym = lv_label_create(screen);
    lv_obj_set_style_text_font(vsym, theme_text_font(16), LV_PART_MAIN);
    lv_obj_set_style_text_color(vsym, NOTHING_GREY, LV_PART_MAIN);
    lv_label_set_text(vsym, LV_SYMBOL_VOLUME_MAX);
    lv_obj_align(vsym, LV_ALIGN_TOP_LEFT, 32, 92);

    vol_slider = lv_slider_create(screen);
    lv_obj_set_size(vol_slider, 230, 20);
    lv_obj_align(vol_slider, LV_ALIGN_TOP_MID, -6, 92);
    lv_slider_set_range(vol_slider, 0, 100);
    lv_obj_set_style_bg_color(vol_slider, lv_color_make(0x33, 0x33, 0x33), LV_PART_MAIN);
    lv_obj_set_style_bg_color(vol_slider, lv_color_white(), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(vol_slider, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_pad_all(vol_slider, 5, LV_PART_KNOB);
    lv_obj_clear_flag(vol_slider, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(vol_slider, on_volume, LV_EVENT_VALUE_CHANGED, NULL);

    vol_pct = lv_label_create(screen);
    lv_obj_set_style_text_font(vol_pct, theme_text_font(14), LV_PART_MAIN);
    lv_obj_set_style_text_color(vol_pct, NOTHING_WHITE, LV_PART_MAIN);
    lv_obj_align(vol_pct, LV_ALIGN_TOP_RIGHT, -20, 94);

    // ---- Quick toggle pills: Bluetooth, USB mount, Platform ----
    const int PW = 118, PH = 46, PY = 130;
    toggle_btn = lv_obj_create(screen);          // Bluetooth / notifications
    lv_obj_set_size(toggle_btn, PW, PH);
    lv_obj_align(toggle_btn, LV_ALIGN_TOP_MID, -(PW + 8), PY);
    lv_obj_set_style_radius(toggle_btn, 12, LV_PART_MAIN);
    lv_obj_set_style_border_width(toggle_btn, 0, LV_PART_MAIN);
    lv_obj_clear_flag(toggle_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(toggle_btn, on_toggle, LV_EVENT_CLICKED, NULL);
    toggle_label = lv_label_create(toggle_btn);
    lv_obj_set_style_text_font(toggle_label, theme_text_font(16), LV_PART_MAIN);
    lv_label_set_text(toggle_label, LV_SYMBOL_BLUETOOTH "  BT");
    lv_obj_center(toggle_label);

    usb_pill = lv_obj_create(screen);            // USB mount
    lv_obj_set_size(usb_pill, PW, PH);
    lv_obj_align(usb_pill, LV_ALIGN_TOP_MID, 0, PY);
    lv_obj_set_style_radius(usb_pill, 12, LV_PART_MAIN);
    lv_obj_set_style_border_width(usb_pill, 0, LV_PART_MAIN);
    lv_obj_clear_flag(usb_pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(usb_pill, on_usb, LV_EVENT_CLICKED, NULL);
    usb_lbl = lv_label_create(usb_pill);
    lv_obj_set_style_text_font(usb_lbl, theme_text_font(16), LV_PART_MAIN);
    lv_label_set_text(usb_lbl, LV_SYMBOL_USB "  USB");
    lv_obj_center(usb_lbl);

    platform_btn = lv_obj_create(screen);        // iOS / Android
    lv_obj_set_size(platform_btn, PW, PH);
    lv_obj_align(platform_btn, LV_ALIGN_TOP_MID, (PW + 8), PY);
    lv_obj_set_style_radius(platform_btn, 12, LV_PART_MAIN);
    lv_obj_set_style_border_width(platform_btn, 0, LV_PART_MAIN);
    lv_obj_clear_flag(platform_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(platform_btn, on_platform, LV_EVENT_CLICKED, NULL);
    platform_label = lv_label_create(platform_btn);
    lv_obj_set_style_text_font(platform_label, theme_text_font(16), LV_PART_MAIN);
    lv_label_set_text(platform_label, LV_SYMBOL_HOME "  iOS");
    lv_obj_center(platform_label);

    status_label = lv_label_create(screen);
    lv_obj_set_style_text_font(status_label, theme_text_font(14), LV_PART_MAIN);
    lv_obj_set_style_text_color(status_label, NOTHING_GREY, LV_PART_MAIN);
    lv_obj_set_style_text_align(status_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_label_set_text(status_label, "Notifications off");
    lv_obj_align(status_label, LV_ALIGN_TOP_MID, 0, 186);

    list_box = lv_obj_create(screen);
    // Narrower than the screen and ending above the CLEAR button so the list's
    // corners stay inside the display's rounded bottom corners.
    lv_obj_set_size(list_box, 340, 198);
    lv_obj_align(list_box, LV_ALIGN_TOP_MID, 0, 228);
    lv_obj_set_style_bg_color(list_box, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_border_color(list_box, lv_color_make(0x33, 0x33, 0x33), LV_PART_MAIN);
    lv_obj_set_style_border_width(list_box, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(list_box, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_all(list_box, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_row(list_box, 6, LV_PART_MAIN);
    lv_obj_set_scroll_dir(list_box, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list_box, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_layout(list_box, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(list_box, LV_FLEX_FLOW_COLUMN);

    // CLEAR button, bottom-centered (kept clear of the display's rounded corners).
    lv_obj_t *clear_btn = lv_obj_create(screen);
    lv_obj_set_size(clear_btn, 220, 42);
    lv_obj_align(clear_btn, LV_ALIGN_BOTTOM_MID, 0, -22);
    // Destructive action: black with a red outline + red text (Nothing-OS style).
    lv_obj_set_style_bg_color(clear_btn, lv_color_hex(0x140808), LV_PART_MAIN);
    lv_obj_set_style_border_color(clear_btn, NOTHING_RED, LV_PART_MAIN);
    lv_obj_set_style_border_width(clear_btn, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(clear_btn, 8, LV_PART_MAIN);
    lv_obj_clear_flag(clear_btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(clear_btn, on_clear, LV_EVENT_CLICKED, NULL);
    lv_obj_t *clear_lbl = lv_label_create(clear_btn);
    lv_obj_set_style_text_font(clear_lbl, theme_text_font(16), LV_PART_MAIN);
    lv_obj_set_style_text_color(clear_lbl, NOTHING_RED, LV_PART_MAIN);
    lv_label_set_text(clear_lbl, "CLEAR");
    lv_obj_center(clear_lbl);

    lv_obj_add_event_cb(screen, on_gesture, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(screen, on_screen_unload, LV_EVENT_SCREEN_UNLOAD_START, NULL);

    build_confirm_overlay();   // last, so it sits above every other child

    refresh_timer = lv_timer_create(on_refresh, 1000, NULL);
}

void notifications_screen_show()
{
    lv_obj_t *from = lv_screen_active();
    if (from != screen) s_return = from;   // where swipe-up / back returns to
    confirm_hide();                        // never reopen with the confirm armed
    show_brightness(settings_get_brightness());
    show_volume(music_player_get_volume());
    update_status();
    rebuild_list();
    lv_scr_load(screen);
}

bool notifications_screen_is_active() { return lv_screen_active() == screen; }
