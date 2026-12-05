#include "flashlight_screen.h"
#include <lvgl.h>
#include <LilyGoLib.h>   // instance.setBrightness(), DEVICE_MAX_BRIGHTNESS_LEVEL

// Defined in main.cpp
void clock_screen_show();               // the home screen (watch face)
void ui_keep_awake(bool on);            // suppress dimming while shown
void clock_screen_restore_brightness(); // back to the user's brightness level

// ---- tuning ----------------------------------------------------------------
static const int FL_MAX      = DEVICE_MAX_BRIGHTNESS_LEVEL;
static const int FL_MIN      = DEVICE_MAX_BRIGHTNESS_LEVEL / 10; // never fully dark
static const int FL_DRAG_PX  = 12;   // finger travel before a touch is a swipe, not a tap
static const int FL_FULL_PX  = 300;  // finger travel for the whole MIN..MAX range
static const int FL_TOP_EDGE = 40;   // leave the top edge to the pull-down shade
static const uint32_t FL_PCT_HIDE_MS = 1500;

// ---- state -----------------------------------------------------------------
static lv_obj_t   *fl_screen   = nullptr;
static lv_obj_t   *fl_pct      = nullptr;   // big "70%" readout while swiping
static lv_timer_t *fl_boost    = nullptr;   // re-asserts our level every second
static lv_timer_t *fl_pct_hide = nullptr;   // hides the readout after a swipe

static int     s_level       = FL_MAX;      // current torch brightness
static int     s_start_level = FL_MAX;      // level when the finger went down
static int32_t s_start_y     = 0;           // y where the finger went down
static bool    s_dragging    = false;       // this touch has become a swipe
static bool    s_ignore      = false;       // touch began on the top edge

static int level_to_pct(int lvl) { return (lvl * 100 + FL_MAX / 2) / FL_MAX; }

// Re-assert our level every second: Auto brightness may retune the panel
// on its own 1 Hz tick.
static void fl_apply(lv_timer_t *) { instance.setBrightness(s_level); }

static void fl_hide_pct(lv_timer_t *t)
{
    lv_obj_add_flag(fl_pct, LV_OBJ_FLAG_HIDDEN);
    lv_timer_pause(t);
}

// ---- touch: swipe up/down = brightness, plain tap = exit ------------------
static void fl_on_pressed(lv_event_t *e)
{
    lv_point_t p;
    lv_indev_get_point(lv_event_get_indev(e), &p);
    s_ignore      = (p.y < FL_TOP_EDGE);
    s_start_y     = p.y;
    s_start_level = s_level;
    s_dragging    = false;
}

static void fl_on_pressing(lv_event_t *e)
{
    if (s_ignore) return;
    lv_point_t p;
    lv_indev_get_point(lv_event_get_indev(e), &p);
    int32_t dy = s_start_y - p.y;   // finger moving UP = positive = brighter

    if (!s_dragging) {
        if (dy > -FL_DRAG_PX && dy < FL_DRAG_PX) return;   // still a tap
        s_dragging = true;
        lv_timer_pause(fl_pct_hide);
        lv_obj_clear_flag(fl_pct, LV_OBJ_FLAG_HIDDEN);
    }

    int lvl = s_start_level + (int)(dy * (FL_MAX - FL_MIN) / FL_FULL_PX);
    if (lvl < FL_MIN) lvl = FL_MIN;
    if (lvl > FL_MAX) lvl = FL_MAX;
    if (lvl == s_level) return;

    s_level = lvl;
    instance.setBrightness(s_level);
    lv_label_set_text_fmt(fl_pct, "%d%%", level_to_pct(s_level));
}

static void fl_on_released(lv_event_t *)
{
    if (s_ignore) return;
    if (s_dragging) {                       // end of a swipe: just fade the readout
        lv_timer_reset(fl_pct_hide);
        lv_timer_resume(fl_pct_hide);
        return;
    }
    clock_screen_show();                    // plain tap: close the "app", go home
}

// Cleanup runs however we leave (tap, notification, pull-down shade...),
// so the watch never stays at torch brightness or awake forever.
static void fl_on_unloaded(lv_event_t *)
{
    if (fl_boost)    lv_timer_pause(fl_boost);
    if (fl_pct_hide) lv_timer_pause(fl_pct_hide);
    if (fl_pct)      lv_obj_add_flag(fl_pct, LV_OBJ_FLAG_HIDDEN);
    ui_keep_awake(false);
    clock_screen_restore_brightness();      // back to what it was before the torch
}

// ---- build / show ------------------------------------------------------------
void flashlight_screen_create()
{
    fl_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(fl_screen, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(fl_screen, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(fl_screen, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(fl_screen, 0, LV_PART_MAIN);
    lv_obj_clear_flag(fl_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(fl_screen, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(fl_screen, fl_on_pressed,  LV_EVENT_PRESSED,  NULL);
    lv_obj_add_event_cb(fl_screen, fl_on_pressing, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(fl_screen, fl_on_released, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(fl_screen, fl_on_unloaded, LV_EVENT_SCREEN_UNLOADED, NULL);

    lv_obj_t *hint = lv_label_create(fl_screen);
    lv_label_set_text(hint, "swipe up/down: brightness\ntap: exit");
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_color(hint, lv_color_make(0x66, 0x66, 0x66), LV_PART_MAIN);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -14);

    fl_pct = lv_label_create(fl_screen);
    lv_obj_set_style_text_font(fl_pct, &lv_font_montserrat_32, LV_PART_MAIN);
    lv_obj_set_style_text_color(fl_pct, lv_color_make(0x44, 0x44, 0x44), LV_PART_MAIN);
    lv_label_set_text(fl_pct, "100%");
    lv_obj_center(fl_pct);
    lv_obj_add_flag(fl_pct, LV_OBJ_FLAG_HIDDEN);

    fl_boost = lv_timer_create(fl_apply, 1000, NULL);
    lv_timer_pause(fl_boost);
    fl_pct_hide = lv_timer_create(fl_hide_pct, FL_PCT_HIDE_MS, NULL);
    lv_timer_pause(fl_pct_hide);
}

void flashlight_screen_show()
{
    s_level = FL_MAX;          // the torch always starts at full power
    ui_keep_awake(true);       // wake up and stop the dim timer
    fl_apply(nullptr);
    if (fl_boost) lv_timer_resume(fl_boost);
    if (fl_pct)   lv_obj_add_flag(fl_pct, LV_OBJ_FLAG_HIDDEN);
    lv_scr_load(fl_screen);
}

bool flashlight_screen_is_active() { return lv_screen_active() == fl_screen; }