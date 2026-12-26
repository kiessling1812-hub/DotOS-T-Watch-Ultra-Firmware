// apps_screen.cpp - see apps_screen.h.
//
// The unified launcher, organised as category sub-menus. The home screen is a
// scrolling grid of squircle tiles (DotOS design language, docs/design/):
// Notifications, the five categories and Settings, each with a small icon drawn
// from plain LVGL shapes. A category opens a short, readable list; detectors
// appear inline as ON/OFF toggle rows, launchers open their screen.
//
// No bitmaps, no drag-reorder, no mode gating. Kept narrow and centred so the
// content stays clear of the panel's rounded corners.
#include "apps_screen.h"
#include "theme.h"
#include "face_watch.h"     // accent colour (the tile grid is refilled when it changes)
#include "pin_pad_screen.h"   // Offense double opt-in: consent -> PIN pad
#include "argus_mode.h"       // is_offense_unlocked()

#include <LilyGoLib.h>
#include <stdint.h>
#include <cstring>

// Detector toggle APIs (uniform start/stop/is_running).
#include "airtag.h"
#include "flipper.h"
#include "skimmer.h"
#include "flock.h"
#include "evil_twin.h"
#include "handshake.h"
#include "tracker_sweep.h"

// Defined in main.cpp.
void clock_screen_show();
void main_loop_request_lvgl_priority(int cycles);

// Launcher targets - forward-declared (names verified against the headers).
void notifications_screen_show();
bool clock_has_unread_notifications();      // main.cpp
void clock_notifications_acknowledge();     // main.cpp
void music_screen_show();
void find_screen_show();
void compass_screen_show();
void presence_screen_show();
void map_screen_show();
void map_gpx_picker_show();
void level_screen_show();
void flip_rec_screen_show();
void threat_radar_screen_show();
void tracker_timeline_screen_show();
void spycam_screen_show();
void nfc_field_screen_show();
void pet_screen_show();
void wifi_screen_show();
void analyze_screen_show();
void deauth_screen_show();
void loot_screen_show();
void beacon_spam_screen_show();
void deauth_attack_screen_show();
void rogue_ap_screen_show();
void probe_sniffer_screen_show();
void mouse_screen_show();
void tesla_cp_screen_show();
void tpms_screen_show();
void pager_screen_show();
void aprs_screen_show();
void meshtastic_screen_show();
void wardriver_screen_show();   // recon, now a Defense launcher entry
void usb_sd_screen_show();
void face_watch_screen_show();
void alarm_screen_show();
void stopwatch_screen_show();
void timer_screen_show();
void calendar_screen_show();
void world_clock_screen_show();
void sun_moon_screen_show();
void health_screen_show();
void flashlight_screen_show();
void http_requests_show();
void movie_sync_screen_show();
void settings_screen_show();
void ota_screen_show();
void sd_web_screen_show();

static const lv_color_t AW   = lv_color_hex(0xFFFFFF);            // title text
static const lv_color_t AG   = lv_color_hex(0x9A9A9A);            // secondary
static const lv_color_t AR   = lv_color_hex(0xE02020);           // accent red
static const lv_color_t AROW = ARGUS_TILE;                       // row fill
static const lv_color_t AOFF = ARGUS_RAISED;                     // toggle OFF pill

namespace {

enum Cat { CAT_TRACKING = 0, CAT_DEFENSE, CAT_OFFENSE, CAT_COMMS, CAT_APPS, CAT_TIMECLOCK, CAT_COUNT };
const char *CAT_NAME[CAT_COUNT] = { "TRACKING", "DEFENSE", "OFFENSE", "COMMS", "APPS", "TIME & CLOCK" };

struct Entry {
    const char *title;
    Cat         cat;
    bool        toggle;             // true = ON/OFF row, false = launcher
    void      (*launch)();
    bool      (*t_start)();
    void      (*t_stop)();
    bool      (*t_running)();
};

#define L(title, cat, fn)              { title, cat, false, fn, nullptr, nullptr, nullptr }
#define T(title, cat, st, sp, run)     { title, cat, true, nullptr, st, sp, run }

const Entry ENTRIES[] = {
    // --- Tracking: who/what is tracking or near me -----------------------
    T("AirTag (Find My)", CAT_TRACKING, airtag_start,        airtag_stop,        airtag_is_running),
    T("Trackers",         CAT_TRACKING, tracker_sweep_start, tracker_sweep_stop, tracker_sweep_is_running),
    T("Flock / Surveil.", CAT_TRACKING, flock_start,         flock_stop,         flock_is_running),
    L("Threat Radar",     CAT_TRACKING, threat_radar_screen_show),
    L("Tracker Timeline", CAT_TRACKING, tracker_timeline_screen_show),
    L("Spycam Detector",  CAT_TRACKING, spycam_screen_show),

    // --- Defense: activations + defensive sensing ------------------------
    L("Presence Radar",   CAT_DEFENSE, presence_screen_show),
    T("Card Skimmers",    CAT_DEFENSE, skimmer_start, skimmer_stop, skimmer_is_running),
    // Notify (phone mirror) is not a menu entry: its on/off toggle already lives
    // in the swipe-down notifications shade, so putting it here just duplicated it.
    L("NFC Field",        CAT_DEFENSE, nfc_field_screen_show),
    L("WiFi Survey",      CAT_DEFENSE, wifi_screen_show),
    L("WiFi Analyze",     CAT_DEFENSE, analyze_screen_show),
    L("Deauth Detector",  CAT_DEFENSE, deauth_screen_show),
    L("Wardriver",        CAT_DEFENSE, wardriver_screen_show),

    // --- Offense: active/attack tools ------------------------------------
    T("Evil Twin",        CAT_OFFENSE, evil_twin_start, evil_twin_stop, evil_twin_is_running),
    T("Pwn (handshake)",  CAT_OFFENSE, handshake_start, handshake_stop, handshake_is_running),
    L("Deauther",         CAT_OFFENSE, deauth_attack_screen_show),
    L("Beacon Spam",      CAT_OFFENSE, beacon_spam_screen_show),
    L("Rogue AP",         CAT_OFFENSE, rogue_ap_screen_show),
    L("Probe Sniffer",    CAT_OFFENSE, probe_sniffer_screen_show),
    L("Loot",             CAT_OFFENSE, loot_screen_show),
    L("BT Mouse",         CAT_OFFENSE, mouse_screen_show),
    L("Tesla Charge",     CAT_OFFENSE, tesla_cp_screen_show),

    // --- Apps: everyday tools --------------------------------------------
    L("Map (GPS/GPX)",    CAT_APPS, map_screen_show),
    L("GPX Track",        CAT_APPS, map_gpx_picker_show),
    L("Compass",          CAT_APPS, compass_screen_show),
    L("Level",            CAT_APPS, level_screen_show),
    L("Flip Rec",         CAT_APPS, flip_rec_screen_show),
    L("Find",             CAT_APPS, find_screen_show),
    L("HexHound",         CAT_APPS, pet_screen_show),
    L("Flashlight",       CAT_APPS, flashlight_screen_show),
    L("HTTP Requests",    CAT_APPS, http_requests_show),
    L("Movie Sync",       CAT_APPS, movie_sync_screen_show),
    L("Firmware OTA",     CAT_APPS, ota_screen_show),
    L("SD over WiFi",     CAT_APPS, sd_web_screen_show),
    L("Meshtastic",       CAT_COMMS, meshtastic_screen_show),
    L("Pager 13:37",      CAT_COMMS, pager_screen_show),
    L("LoRa APRS",        CAT_COMMS, aprs_screen_show),
    L("TPMS",             CAT_APPS, tpms_screen_show),

    // --- Time & Clock ----------------------------------------------------
    L("Alarm",            CAT_TIMECLOCK, alarm_screen_show),
    L("Stopwatch",        CAT_TIMECLOCK, stopwatch_screen_show),
    L("Timer",            CAT_TIMECLOCK, timer_screen_show),
    L("Calendar",         CAT_TIMECLOCK, calendar_screen_show),
    L("World Clock",      CAT_TIMECLOCK, world_clock_screen_show),
    L("Sun / Moon",       CAT_TIMECLOCK, sun_moon_screen_show),
    // USB SD and Facewatch now live inside Settings (pinned gear), not here.
};
#undef L
#undef T
constexpr int ENTRY_COUNT = (int)(sizeof(ENTRIES) / sizeof(ENTRIES[0]));

// Home-tile shortcuts that are not launcher table entries but should still be
// favoritable from the Favorites page.
struct FavExtra { const char *name; void (*launch)(); };
const FavExtra FAV_EXTRA[] = {
    { "Music",  music_screen_show },
    { "Health", health_screen_show },
};
constexpr int FAV_EXTRA_COUNT = (int)(sizeof(FAV_EXTRA) / sizeof(FAV_EXTRA[0]));

}  // namespace

// ---- Favoritable targets (Favorites / shortcuts page) ----------------------
// Every launcher entry (the ON/OFF detector toggles are excluded) plus the two
// home-tile shortcuts above. Addressed by NAME so the Favorites file survives a
// table reordering across firmware updates.
int apps_fav_count()
{
    int n = 0;
    for (const Entry &e : ENTRIES) if (!e.toggle) n++;
    return n + FAV_EXTRA_COUNT;
}

const char *apps_fav_name(int i)
{
    if (i < 0) return nullptr;
    for (const Entry &e : ENTRIES) { if (e.toggle) continue; if (i == 0) return e.title; i--; }
    if (i < FAV_EXTRA_COUNT) return FAV_EXTRA[i].name;
    return nullptr;
}

void apps_fav_launch_by_name(const char *name)
{
    if (!name) return;
    for (const Entry &e : ENTRIES) if (!e.toggle && e.launch && strcmp(e.title, name) == 0) { e.launch(); return; }
    for (const FavExtra &x : FAV_EXTRA) if (strcmp(x.name, name) == 0) { x.launch(); return; }
}

static lv_obj_t *s_home = nullptr;              // Notifications + category rows
static lv_obj_t *s_cat_screen[CAT_COUNT] = {};  // one PRE-BUILT screen per category

// Toggle pills across all category screens, so opening a category can refresh
// them from the live detector state (they may have changed elsewhere).
static lv_obj_t *s_pill[24];
static int       s_pill_entry[24];
static int       s_pill_n = 0;

// ---- row + list helpers -----------------------------------------------------

static lv_obj_t *make_list(lv_obj_t *screen, const char *title, lv_obj_t **title_out)
{
    lv_obj_set_style_bg_color(screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *hdr = lv_label_create(screen);
    lv_obj_set_style_text_font(hdr, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_color(hdr, AG, LV_PART_MAIN);
    lv_obj_set_style_text_letter_space(hdr, 3, LV_PART_MAIN);
    lv_label_set_text(hdr, title);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 26);
    if (title_out) *title_out = hdr;

    // Narrow + centred so text stays clear of the round display's curve.
    lv_obj_t *list = lv_obj_create(screen);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, 344, 396);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 64);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_pad_all(list, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_row(list, 8, LV_PART_MAIN);
    lv_obj_set_layout(list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    return list;
}

// A full-width row: title left, right-side accessory (chevron or pill), returned
// so toggle rows can restyle it. cb gets `ud` as user data.
static lv_obj_t *make_row(lv_obj_t *list, const char *title, const char *right,
                          lv_color_t title_col, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *row = lv_obj_create(list);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_height(row, 60);
    lv_obj_set_style_bg_color(row, AROW, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(row, ARGUS_R_ROW, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(row, 20, LV_PART_MAIN);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, ud);

    lv_obj_t *t = lv_label_create(row);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(t, title_col, LV_PART_MAIN);
    lv_label_set_text(t, title);
    lv_obj_align(t, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *r = lv_label_create(row);
    lv_obj_set_style_text_font(r, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_color(r, AG, LV_PART_MAIN);
    lv_label_set_text(r, right ? right : LV_SYMBOL_RIGHT);
    lv_obj_align(r, LV_ALIGN_RIGHT_MID, 0, 0);
    return r;
}

static void set_pill(lv_obj_t *pill, bool on)
{
    lv_label_set_text(pill, on ? "ON" : "OFF");
    lv_obj_set_style_text_color(pill, on ? lv_color_black() : AG, LV_PART_MAIN);
    lv_obj_set_style_bg_color(pill, on ? ARGUS_ACCENT : AOFF, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(pill, ARGUS_R_PILL, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(pill, 14, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(pill, 4, LV_PART_MAIN);
}

// ---- callbacks --------------------------------------------------------------

static void on_launch(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < ENTRY_COUNT && ENTRIES[idx].launch) ENTRIES[idx].launch();
}

static void on_toggle(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx < 0 || idx >= ENTRY_COUNT || !ENTRIES[idx].toggle) return;
    if (ENTRIES[idx].t_running()) ENTRIES[idx].t_stop();
    else                          ENTRIES[idx].t_start();   // may no-op on radio conflict
    for (int k = 0; k < s_pill_n; k++)
        set_pill(s_pill[k], ENTRIES[s_pill_entry[k]].t_running());
}

static void refresh_pills()
{
    for (int k = 0; k < s_pill_n; k++)
        set_pill(s_pill[k], ENTRIES[s_pill_entry[k]].t_running());
}

// Category screens are PRE-BUILT at boot; opening one just refreshes its toggle
// pills and loads it. Crucially we do NOT clean/rebuild objects here: this runs
// inside the row's CLICKED callback, and deleting/creating LVGL objects mid-event
// corrupts the touch input state (the earlier version did that and froze touch).
static void open_category(Cat c)
{
    if (c < 0 || c >= CAT_COUNT || !s_cat_screen[c]) return;
    refresh_pills();
    lv_scr_load(s_cat_screen[c]);
}

// Offense holds active RF/network attack tools, so opening it requires explicit
// consent: a "Red team" modal the user must Accept, or dismiss with X to back
// out. Deliberately shown every time - it is a use-authorisation gate, not a
// one-off notice.
static lv_obj_t *s_offense_modal = nullptr;

// After consent + a correct PIN, land back on the Offense category (the PIN pad
// calls this on a successful unlock via pin_pad_screen_show_then).
static void open_offense_after_pin() { open_category(CAT_OFFENSE); }

// Delete the scrim ASYNC: we are inside a CLICKED callback of a button that is a
// DESCENDANT of the scrim, so deleting it synchronously here frees the object
// still dispatching the event - which corrupts LVGL's input state and freezes
// the touchscreen. lv_obj_delete_async defers the free to after event handling,
// the same pattern the dim-gate / wake-blocker / find overlays use.
static void offense_modal_close(lv_event_t *)
{
    if (s_offense_modal) { lv_obj_delete_async(s_offense_modal); s_offense_modal = nullptr; }
}

static void offense_modal_accept(lv_event_t *)
{
    if (s_offense_modal) { lv_obj_delete_async(s_offense_modal); s_offense_modal = nullptr; }
    // Second gate of the double opt-in: after the consent card, require the
    // Offense PIN (same pad as Settings / the side-button knock). A correct PIN
    // enters Offense and returns here to the Offense category.
    pin_pad_screen_show_then(open_offense_after_pin);
}

static void show_offense_consent()
{
    if (s_offense_modal) return;
    lv_obj_t *scrim = lv_obj_create(lv_layer_top());
    s_offense_modal = scrim;
    lv_obj_remove_style_all(scrim);
    lv_obj_set_size(scrim, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(scrim, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scrim, LV_OPA_70, LV_PART_MAIN);
    lv_obj_add_flag(scrim, LV_OBJ_FLAG_CLICKABLE);   // swallow taps on the menu behind
    lv_obj_clear_flag(scrim, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *card = lv_obj_create(scrim);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 324, 324);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_hex(0x141414), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(card, 18, LV_PART_MAIN);
    lv_obj_set_style_border_color(card, AR, LV_PART_MAIN);
    lv_obj_set_style_border_width(card, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_all(card, 18, LV_PART_MAIN);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *x = lv_button_create(card);
    lv_obj_set_size(x, 42, 42);
    lv_obj_align(x, LV_ALIGN_TOP_RIGHT, 6, -6);
    lv_obj_set_style_radius(x, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(x, AOFF, LV_PART_MAIN);
    lv_obj_add_event_cb(x, offense_modal_close, LV_EVENT_CLICKED, NULL);
    lv_obj_t *xl = lv_label_create(x);
    lv_obj_set_style_text_color(xl, AW, LV_PART_MAIN);
    lv_label_set_text(xl, LV_SYMBOL_CLOSE);
    lv_obj_center(xl);

    lv_obj_t *title = lv_label_create(card);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, LV_PART_MAIN);
    lv_obj_set_style_text_color(title, AR, LV_PART_MAIN);
    lv_label_set_text(title, "Red team");
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 0, 6);

    lv_obj_t *body = lv_label_create(card);
    lv_obj_set_style_text_font(body, theme_text_font(16), LV_PART_MAIN);
    lv_obj_set_style_text_color(body, AG, LV_PART_MAIN);
    lv_obj_set_width(body, 288);
    lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
    lv_label_set_text(body,
        "Active RF and network tools.\n\n"
        "Use them only on devices and networks you own or are explicitly "
        "authorized to test. Misuse may be illegal.");
    lv_obj_align(body, LV_ALIGN_TOP_LEFT, 0, 52);

    lv_obj_t *acc = lv_button_create(card);
    lv_obj_set_size(acc, 288, 58);
    lv_obj_align(acc, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(acc, AR, LV_PART_MAIN);
    lv_obj_set_style_radius(acc, 12, LV_PART_MAIN);
    lv_obj_add_event_cb(acc, offense_modal_accept, LV_EVENT_CLICKED, NULL);
    lv_obj_t *al = lv_label_create(acc);
    lv_obj_set_style_text_font(al, theme_text_font(16), LV_PART_MAIN);
    lv_obj_set_style_text_color(al, AW, LV_PART_MAIN);
    lv_label_set_text(al, "Accept");
    lv_obj_center(al);
}

// Offense is a double opt-in: a consent card, then the PIN pad. Once Offense
// is unlocked this session (via any route) it opens directly.
static void on_cat_row_for(Cat c)
{
    if (c == CAT_OFFENSE && !is_offense_unlocked()) show_offense_consent();
    else                                            open_category(c);
}

// Nav convention: LEFT -> home clock. On a category page, UP (or RIGHT) goes
// back up to the Apps home; on the Apps home itself, LEFT/RIGHT go home.
static void on_home_gesture(lv_event_t *e)
{
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_event_get_indev(e));
    if (dir == LV_DIR_LEFT || dir == LV_DIR_RIGHT) clock_screen_show();
}

static void on_cat_gesture(lv_event_t *e)
{
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_event_get_indev(e));
    if (dir == LV_DIR_LEFT)                        clock_screen_show();
    else if (dir == LV_DIR_TOP || dir == LV_DIR_RIGHT) lv_scr_load(s_home);
}

// ---- build ------------------------------------------------------------------

// Build ONE category's screen once, at boot: its rows are created here, never
// during a tap. Toggle rows record their pill so open_category() can refresh it.
static void build_category_screen(Cat c)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_t *list = make_list(scr, CAT_NAME[c], NULL);
    for (int i = 0; i < ENTRY_COUNT; i++) {
        if (ENTRIES[i].cat != c) continue;
        if (ENTRIES[i].toggle) {
            lv_obj_t *pill = make_row(list, ENTRIES[i].title, "OFF", AW,
                                      on_toggle, (void *)(intptr_t)i);
            set_pill(pill, ENTRIES[i].t_running());
            if (s_pill_n < (int)(sizeof(s_pill) / sizeof(s_pill[0]))) {
                s_pill[s_pill_n]       = pill;
                s_pill_entry[s_pill_n] = i;
                s_pill_n++;
            }
        } else {
            make_row(list, ENTRIES[i].title, LV_SYMBOL_RIGHT, AW,
                     on_launch, (void *)(intptr_t)i);
        }
    }
    lv_obj_add_event_cb(scr, on_cat_gesture, LV_EVENT_GESTURE, NULL);
    s_cat_screen[c] = scr;
}

// ---- home tiles -----------------------------------------------------------

namespace {

enum HomeTile { HT_NOTIFY = 0, HT_TRACKING, HT_DEFENSE, HT_OFFENSE, HT_APPS, HT_TIMECLOCK, HT_SETTINGS, HT_MUSIC, HT_HEALTH, HT_COMMS, HT_COUNT };

// The order tiles appear in the MENU grid. Time & Clock first, Notifications
// second (per the day-to-day use of the watch); Settings is not a tile here - it
// is the pinned gear in the corner - so it is left out of this list.
constexpr HomeTile kHomeOrder[] = {
    HT_TIMECLOCK, HT_NOTIFY, HT_APPS, HT_MUSIC, HT_HEALTH, HT_COMMS, HT_TRACKING, HT_DEFENSE, HT_OFFENSE,
};
constexpr int kHomeOrderCount = (int)(sizeof(kHomeOrder) / sizeof(kHomeOrder[0]));

constexpr int TILE_SIZE = 158;

// Small shape helpers for the icons: every icon is a few plain LVGL objects.
lv_obj_t *shape(lv_obj_t *parent, int x, int y, int w, int h, int radius, lv_color_t bg)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_radius(o, radius, LV_PART_MAIN);
    lv_obj_set_style_bg_color(o, bg, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

// A hatched shape that keeps its rounded outline: the stripes live in a child that
// the parent's corner clip trims to the radius (a bg image alone stays square).
lv_obj_t *hatch_shape(lv_obj_t *parent, int x, int y, int w, int h, int radius,
                      lv_color_t bg, lv_color_t stripe)
{
    lv_obj_t *o = shape(parent, x, y, w, h, radius, bg);
    lv_obj_set_style_clip_corner(o, true, LV_PART_MAIN);
    lv_obj_t *s = lv_obj_create(o);
    lv_obj_remove_style_all(s);
    lv_obj_set_size(s, w, h);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_CLICKABLE);
    argus_style_hatch(s, stripe);
    return o;
}

lv_obj_t *ring(lv_obj_t *parent, int x, int y, int d, int width, lv_color_t col)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, d, d);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_border_color(o, col, LV_PART_MAIN);
    lv_obj_set_style_border_width(o, width, LV_PART_MAIN);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

// A static arc segment (no knob, no indicator): a `d`x`d` arc centred in its own
// box, drawn only between start_deg and end_deg (LVGL angles: 0 = 3 o'clock,
// clockwise). Used for the broadcast "signal" marks.
lv_obj_t *arc_seg(lv_obj_t *parent, int x, int y, int d, int width,
                  int start_deg, int end_deg, lv_color_t col)
{
    lv_obj_t *a = lv_arc_create(parent);
    lv_obj_remove_style_all(a);
    lv_obj_set_size(a, d, d);
    lv_obj_set_pos(a, x, y);
    lv_arc_set_bg_angles(a, start_deg, end_deg);
    lv_obj_set_style_arc_color(a, col, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, width, LV_PART_MAIN);
    lv_obj_remove_flag(a, LV_OBJ_FLAG_CLICKABLE);
    return a;
}

// The icon sits in a 96 x 80 box at the top-left of the tile.
void build_icon(lv_obj_t *box, HomeTile t)
{
    const lv_color_t ink = ARGUS_CREAM, acc = ARGUS_ACCENT;
    switch (t) {
    case HT_NOTIFY:        // hatched disc + the orange dot
        hatch_shape(box, 2, 2, 66, 66, LV_RADIUS_CIRCLE, ARGUS_TILE, ink);
        shape(box, 34, 30, 40, 40, LV_RADIUS_CIRCLE, acc);
        break;
    case HT_TRACKING:      // radar rings + a contact
        ring(box, 0, 0, 74, 3, ink);
        ring(box, 20, 20, 34, 3, ink);
        shape(box, 52, 14, 14, 14, LV_RADIUS_CIRCLE, acc);
        break;
    case HT_DEFENSE:       // padlock: body + shackle, accent keyhole
    {
        // Shackle: the top half of a ring (a clean "n"), with two short legs down
        // into the body. Drawn with the arc primitive so there is no seam.
        arc_seg(box, 26, 10, 44, 7, 180, 360, ink);   // centre (48,32), r 22
        shape(box, 26, 30, 7, 12, 2, ink);            // left leg
        shape(box, 63, 30, 7, 12, 2, ink);            // right leg
        // Body: a rounded rect. The keyhole (accent) is a small circle with a
        // short stem, punched in the accent colour.
        shape(box, 20, 38, 56, 40, 10, ink);          // lock body
        shape(box, 43, 50, 12, 12, LV_RADIUS_CIRCLE, acc);  // keyhole hole
        shape(box, 45, 58, 8, 12, 3, acc);            // keyhole stem
        break;
    }
    case HT_OFFENSE:       // crosshair
        ring(box, 0, 0, 74, 3, acc);
        shape(box, 35, 0, 4, 74, 2, ink);
        shape(box, 0, 35, 74, 4, 2, ink);
        shape(box, 29, 29, 16, 16, LV_RADIUS_CIRCLE, acc);
        break;
    case HT_APPS:          // 2 x 2 squircles, one orange
        shape(box, 0, 0, 34, 34, 11, ink);
        shape(box, 40, 0, 34, 34, 11, ink);
        shape(box, 0, 40, 34, 34, 11, ink);
        shape(box, 40, 40, 34, 34, 11, acc);
        break;
    case HT_TIMECLOCK: {   // dial with two hands
        ring(box, 0, 0, 74, 3, ink);
        shape(box, 35, 12, 4, 26, 2, ink);       // minute hand
        shape(box, 37, 35, 22, 4, 2, ink);       // hour hand
        shape(box, 31, 31, 12, 12, LV_RADIUS_CIRCLE, acc);
        break; }
    case HT_SETTINGS:      // three sliders
        for (int i = 0; i < 3; i++) {
            shape(box, 0, 6 + i * 26, 74, 6, 3, ARGUS_RAISED);
            shape(box, 0, 6 + i * 26, 20 + i * 18, 6, 3, ink);
            shape(box, 14 + i * 20, i * 26, 18, 18, LV_RADIUS_CIRCLE, acc);
        }
        break;
    case HT_MUSIC: {       // cassette: cream body outline, label strip, two reels (one orange)
        shape(box, 4, 14, 88, 54, 12, ink);              // cream body
        shape(box, 8, 18, 80, 46, 9, ARGUS_TILE);        // punch the inside back to the tile -> outline
        shape(box, 30, 22, 36, 6, 2, acc);               // label / tape strip
        ring(box, 17, 33, 22, 3, ink);                   // left reel
        shape(box, 25, 41, 6, 6, LV_RADIUS_CIRCLE, ink);
        ring(box, 57, 33, 22, 3, acc);                   // right reel
        shape(box, 65, 41, 6, 6, LV_RADIUS_CIRCLE, acc);
        break; }
    case HT_HEALTH: {      // heart: a 45deg square body + two round lobes, all orange
        // The body is a square rotated 45deg (its bottom corner is the heart tip).
        // It is drawn FIRST, then the two lobes ON TOP cap the two upper edges and
        // hide them completely - so the rotated square's anti-aliased edges never
        // show as a seam through the middle, which was the earlier defect. Each
        // lobe is centred on the midpoint of an upper edge (circle radius = half
        // the square side), so lobes and body meet flush.
        lv_obj_t *pt = shape(box, 29, 22, 34, 34, 4, acc);   // body, centre (46,39)
        lv_obj_set_style_transform_pivot_x(pt, 17, LV_PART_MAIN);
        lv_obj_set_style_transform_pivot_y(pt, 17, LV_PART_MAIN);
        lv_obj_set_style_transform_rotation(pt, 450, LV_PART_MAIN);   // 45.0 deg
        shape(box, 17, 10, 34, 34, LV_RADIUS_CIRCLE, acc);   // left lobe,  centre (34,27)
        shape(box, 41, 10, 34, 34, LV_RADIUS_CIRCLE, acc);   // right lobe, centre (58,27)
        break; }
    case HT_COMMS:         // broadcast signal: an accent source + two radiating arcs
        // Transmitter look (Meshtastic / LoRa / APRS), not a chat app. Both arcs
        // are centred on (18,58); the accent source dot sits there, well clear of
        // the inner arc so it reads as a clean source, not a blob.
        arc_seg(box, -22, 18, 80, 7, 272, 358, ink);     // outer wave (r 40)
        arc_seg(box, -6,  34, 48, 7, 272, 358, ink);     // inner wave (r 24)
        shape(box, 9, 49, 18, 18, LV_RADIUS_CIRCLE, acc);   // source, centre (18,58)
        break;
    default: break;
    }
}

const char *TILE_LABEL[HT_COUNT] = { "Notifications", "Tracking", "Defense", "Offense",
                                      "Apps", "Time & Clock", "Settings", "Music", "Health", "Comms" };

void on_home_tile(lv_event_t *e)
{
    HomeTile t = (HomeTile)(intptr_t)lv_event_get_user_data(e);
    switch (t) {
    case HT_NOTIFY:    clock_notifications_acknowledge(); notifications_screen_show(); break;
    case HT_SETTINGS:  settings_screen_show(); break;
    case HT_MUSIC:     music_screen_show(); break;
    case HT_HEALTH:    health_screen_show(); break;
    case HT_TRACKING:  on_cat_row_for(CAT_TRACKING);  break;
    case HT_DEFENSE:   on_cat_row_for(CAT_DEFENSE);   break;
    case HT_OFFENSE:   on_cat_row_for(CAT_OFFENSE);   break;
    case HT_APPS:      on_cat_row_for(CAT_APPS);      break;
    case HT_TIMECLOCK: on_cat_row_for(CAT_TIMECLOCK); break;
    case HT_COMMS:     on_cat_row_for(CAT_COMMS);     break;
    default: break;
    }
}

lv_obj_t *make_home_tile(lv_obj_t *grid, HomeTile t, bool unread)
{
    // The Notifications tile is coloured only while something is unread.
    const bool lit = (t == HT_NOTIFY) && unread;
    lv_obj_t *tile = lv_obj_create(grid);
    lv_obj_remove_style_all(tile);
    lv_obj_set_size(tile, TILE_SIZE, TILE_SIZE);
    argus_style_tile(tile, lit ? ArgusTile::Accent : ArgusTile::Normal);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_GESTURE_BUBBLE);      // swipes still reach the screen
    // Pressed: lift to the raised tone and shrink a touch (cheap, no animation).
    lv_obj_set_style_bg_color(tile, ARGUS_RAISED, LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_transform_width(tile, -6, LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_transform_height(tile, -6, LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_add_event_cb(tile, on_home_tile, LV_EVENT_CLICKED, (void *)(intptr_t)t);

    // On the coloured (unread) tile the icon is inverted so it stays legible on the accent.
    lv_obj_t *box = lv_obj_create(tile);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, 96, 80);
    lv_obj_set_pos(box, 18, 16);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);
    if (lit) {
        hatch_shape(box, 2, 2, 66, 66, LV_RADIUS_CIRCLE, ARGUS_ACCENT, lv_color_black());
        shape(box, 34, 30, 40, 40, LV_RADIUS_CIRCLE, ARGUS_CREAM);
    } else {
        build_icon(box, t);
    }

    lv_obj_t *l = lv_label_create(tile);
    lv_obj_set_width(l, TILE_SIZE - 38);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(l, theme_text_font(16), LV_PART_MAIN);
    lv_obj_set_style_text_color(l, argus_tile_text(lit ? ArgusTile::Accent : ArgusTile::Normal),
                                LV_PART_MAIN);
    lv_obj_set_style_text_line_space(l, -2, LV_PART_MAIN);
    lv_label_set_text(l, TILE_LABEL[t]);
    lv_obj_align(l, LV_ALIGN_BOTTOM_LEFT, 24, -14);
    return tile;
}

}  // namespace

// The tile grid is refilled (not rebuilt) when the accent colour or the unread state
// changed since it was built: tiles bake their colours in at creation.
static lv_obj_t *s_grid = nullptr;
static uint32_t  s_home_sig = 0;

static uint32_t home_signature()
{
    return (face_accent_rgb() << 1) | (clock_has_unread_notifications() ? 1u : 0u);
}

static void fill_home_tiles()
{
    s_home_sig = home_signature();
    lv_obj_clean(s_grid);
    for (int i = 0; i < kHomeOrderCount; i++)
        make_home_tile(s_grid, kHomeOrder[i], (s_home_sig & 1u) != 0);
}

// Called on the way IN (the clock's swipe), never from inside a tile's own event, so
// nothing being dispatched is freed. Skipped while the home is already on screen.
static void refresh_home_if_stale()
{
    if (!s_home || !s_grid || lv_screen_active() == s_home) return;
    if (home_signature() != s_home_sig) fill_home_tiles();
}

static void build()
{
    // Home: a scrolling grid of squircle tiles.
    s_home = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_home, ARGUS_BG, LV_PART_MAIN);
    lv_obj_clear_flag(s_home, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *hdr = lv_label_create(s_home);
    lv_obj_set_style_text_font(hdr, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_color(hdr, ARGUS_QUIET, LV_PART_MAIN);
    lv_obj_set_style_text_letter_space(hdr, 3, LV_PART_MAIN);
    lv_label_set_text(hdr, "MENU");
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 26);

    lv_obj_t *grid = lv_obj_create(s_home);
    s_grid = grid;
    lv_obj_remove_style_all(grid);
    lv_obj_set_size(grid, 2 * TILE_SIZE + 18 + 8, 410);
    lv_obj_align(grid, LV_ALIGN_TOP_MID, 0, 62);
    lv_obj_set_style_pad_all(grid, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_row(grid, 16, LV_PART_MAIN);
    lv_obj_set_style_pad_column(grid, 18, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(grid, 40, LV_PART_MAIN);   // last row can scroll clear of the corners
    lv_obj_set_layout(grid, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scroll_dir(grid, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(grid, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(grid, LV_OBJ_FLAG_GESTURE_BUBBLE);

    fill_home_tiles();

    // Settings is no longer a tile: it is a gear pinned to the bottom-right of the
    // MENU, always reachable without scrolling. Sits above the grid, so a tap on it
    // opens Settings while a swipe elsewhere still flows to the grid/home gestures.
    lv_obj_t *gear = lv_button_create(s_home);
    lv_obj_set_size(gear, 64, 64);
    // The display's rounded bottom-right corner clips a circle pinned tight to it
    // (the grid already keeps a 40px bottom pad for the same reason), so inset the
    // gear well clear of the corner arc.
    lv_obj_align(gear, LV_ALIGN_BOTTOM_RIGHT, -18, -40);
    lv_obj_set_style_radius(gear, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(gear, ARGUS_RAISED, LV_PART_MAIN);
    lv_obj_set_style_bg_color(gear, ARGUS_ACCENT, LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_border_width(gear, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(gear, 0, LV_PART_MAIN);
    lv_obj_add_flag(gear, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(gear, [](lv_event_t *) { settings_screen_show(); }, LV_EVENT_CLICKED, NULL);
    lv_obj_t *gl = lv_label_create(gear);
    lv_obj_set_style_text_font(gl, &lv_font_montserrat_24, LV_PART_MAIN);
    lv_obj_set_style_text_color(gl, ARGUS_CREAM, LV_PART_MAIN);
    lv_label_set_text(gl, LV_SYMBOL_SETTINGS);
    lv_obj_center(gl);

    lv_obj_add_event_cb(s_home, on_home_gesture, LV_EVENT_GESTURE, NULL);

    // One pre-built screen per category (no rebuilding during a tap).
    for (int c = 0; c < CAT_COUNT; c++) build_category_screen((Cat)c);
}

// ---- public API -------------------------------------------------------------

void apps_screen_create() { if (!s_home) build(); }

void apps_screen_show()
{
    if (!s_home) build();
    refresh_home_if_stale();
    main_loop_request_lvgl_priority(12);   // keep the first flick smooth
    lv_scr_load(s_home);
}

// Shortcut: open the "Apps" category sub-menu directly (the home clock's
// swipe-up), skipping the category list. The full "Menu" is still one swipe-left
// away.
void apps_screen_show_apps_category()
{
    if (!s_home) build();
    refresh_home_if_stale();
    main_loop_request_lvgl_priority(12);   // keep the first flick smooth
    open_category(CAT_APPS);
}

bool apps_screen_is_active()
{
    lv_obj_t *act = lv_screen_active();
    if (act == s_home) return true;
    for (int c = 0; c < CAT_COUNT; c++)
        if (act == s_cat_screen[c]) return true;
    return false;
}
