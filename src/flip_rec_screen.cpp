// flip_rec_screen.cpp - "Flip Rec": records labelled wrist-motion samples to SD
// so the flip-to-off parameters can be tuned offline.
//
// While the screen is open three streams are logged to /FlipRec/<date>.csv:
//   A  ACCEL_CORRECTED at 50 Hz (own virtual sensor, raw int16)
//   G  the shared GYRO_CORRECTED 50 Hz stream (the one flip-to-off uses),
//      kept up with clock_gyro_hold() plus our own result callback
//   P  every new sample of the shared ACCEL_PASSTHROUGH stream via
//      clock_accel_get() (motion wake's stream)
// The shared streams are never configured here, only held, so moving between
// screens can't switch one off under another user. A and G are caught in
// result callbacks so no sample is lost between loop passes.
//
// Four label buttons open/close segments (S/E rows). Lines go to a 32 KB PSRAM
// buffer flushed to SD once a second and on exit. Everything is torn down on
// SCREEN_UNLOAD_START, so BOOT (falls to clock_screen_show) and swipe-right both
// close the segment and flush. The flip detector sees the gyro here too but
// never fires: it needs the clock face and no ui_keep_awake() (logs not_clock).
#include "flip_rec_screen.h"
#include "theme.h"

#include <LilyGoLib.h>
#include <SD.h>
#include <lvgl.h>
#include <esp_heap_caps.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>

// From main.cpp.
void screen_return_to(lv_obj_t *scr);
void ui_keep_awake(bool on);
void clock_accel_hold(bool on);
bool clock_accel_get(float *x, float *y, float *z);
void clock_screen_get_local_time(struct tm *out);
void clock_gyro_hold(bool on);
void flip_params_get(int *level, float *angle_deg, float *peak_dps);

static const lv_color_t NW = lv_color_hex(0xFFFFFF);
static const lv_color_t NG = lv_color_hex(0x9A9A9A);
static const lv_color_t BTN_IDLE = lv_color_hex(0x202020);

static constexpr float    REC_HZ       = 50.0f;
static constexpr size_t   BUF_CAP      = 32 * 1024;
static constexpr size_t   LINE_RESERVE     = 96;     // flush early when less is left
static constexpr uint32_t FLUSH_MS     = 1000;
static constexpr uint32_t STATUS_MS    = 250;
static constexpr uint32_t POLL_MS      = 20;

enum { LBL_FLIP, LBL_TOWARD, LBL_LOOK, LBL_MISC, LBL_COUNT };
static const char *const kTag[LBL_COUNT]  = { "FLIP", "TOWARD", "LOOK", "MISC" };
static const char *const kText[LBL_COUNT] = { "FLIP away", "Toward me", "Look at watch", "Misc" };

static lv_obj_t   *screen     = nullptr;
static lv_obj_t   *s_return   = nullptr;
static lv_obj_t   *s_btn[LBL_COUNT] = {};
static lv_obj_t   *s_status   = nullptr;
static lv_timer_t *s_timer    = nullptr;

static char    *s_buf   = nullptr;   // PSRAM line buffer
static size_t   s_len   = 0;
static File     s_file;
static bool     s_file_ok = false;
static char     s_path[48] = "";
static uint32_t s_bytes = 0;         // bytes written to the file so far
static uint32_t s_open_ms = 0, s_flush_ms = 0, s_status_ms = 0;

static int      s_seg   = 0;         // last segment number
static int      s_cur   = -1;        // open segment label, -1 = none

static bool     s_accel_on = false, s_gyro_on = false;
static bool     s_p_have = false;
static float    s_px = 0, s_py = 0, s_pz = 0;   // last logged P sample

// ---- buffer / SD ----------------------------------------------------------

static void rec_flush()
{
    if (!s_file_ok || s_len == 0) { s_len = 0; return; }
    size_t w = s_file.write((const uint8_t *)s_buf, s_len);
    s_file.flush();
    if (w != s_len) Serial.printf("[fliprec] SD write error: %u of %u bytes\n", (unsigned)w, (unsigned)s_len);
    else            Serial.printf("[fliprec] flush %u bytes\n", (unsigned)w);
    s_bytes += w;
    s_len = 0;
}

static void rec_line(const char *fmt, ...)
{
    if (!s_file_ok || !s_buf) return;
    if (BUF_CAP - s_len < LINE_RESERVE) rec_flush();
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s_buf + s_len, BUF_CAP - s_len, fmt, ap);
    va_end(ap);
    if (n > 0) s_len += ((size_t)n < BUF_CAP - s_len) ? (size_t)n : 0;
}

static void rec_open()
{
    s_file_ok = false;
    s_bytes = 0;
    s_len = 0;
    if (!s_buf) s_buf = (char *)heap_caps_malloc(BUF_CAP, MALLOC_CAP_SPIRAM);
    if (!s_buf) { Serial.println("[fliprec] PSRAM alloc failed"); return; }
    if (!instance.isCardReady()) { Serial.println("[fliprec] SD not ready"); return; }

    struct tm t;
    clock_screen_get_local_time(&t);
    if (!SD.exists("/FlipRec")) SD.mkdir("/FlipRec");
    snprintf(s_path, sizeof(s_path), "/FlipRec/%04d-%02d-%02d_%02d%02d%02d.csv",
             t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    s_file = SD.open(s_path, FILE_WRITE);
    if (!s_file) { Serial.printf("[fliprec] SD open failed: %s\n", s_path); return; }
    s_file_ok = true;
    Serial.printf("[fliprec] file %s\n", s_path);

    int level; float angle, peak;
    flip_params_get(&level, &angle, &peak);
    rec_line("# fliprec %04d-%02d-%02d %02d:%02d:%02d local\n",
             t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    rec_line("# rate accel=%.0fHz gyro=%.0fHz P=shared ACCEL_PASSTHROUGH\n", REC_HZ, REC_HZ);
    rec_line("# gyro_source=corrected (shared)%s\n", s_gyro_on ? "" : " FAILED");
    rec_line("# scale accel=1/4096 g, gyro=2000/32768 dps (lib: accel=%g gyro=%g)\n",
             instance.sensor.getScaling(SensorBHI260AP::ACCEL_CORRECTED),
             instance.sensor.getScaling(SensorBHI260AP::GYRO_CORRECTED));
    rec_line("# motion_level=%d flip_angle_deg=%.0f flip_peak_dps=%.0f\n", level, angle, peak);
    rec_line("# S,t,seg,label | E,t,seg | A,t,x,y,z | G,t,x,y,z | P,t,x,y,z  (t = millis)\n");
}

static void rec_close()
{
    rec_flush();
    if (s_file_ok) {
        s_file.close();
        Serial.printf("[fliprec] closed %s, %u bytes\n", s_path, (unsigned)s_bytes);
    }
    s_file_ok = false;
}

// ---- sensors ----------------------------------------------------------------

// Result callback for both A and G: user_data carries the row letter. Called
// from instance.loop() on the main task, the same one that runs LVGL.
static void on_xyz(uint8_t, uint8_t *data, uint32_t size, uint64_t *, void *user)
{
    if (size < 6) return;
    int16_t x = (int16_t)(data[0] | (data[1] << 8));
    int16_t y = (int16_t)(data[2] | (data[3] << 8));
    int16_t z = (int16_t)(data[4] | (data[5] << 8));
    rec_line("%c,%lu,%d,%d,%d\n", (char)(intptr_t)user, (unsigned long)millis(), x, y, z);
}

static bool sensor_on(SensorBHI260AP::BoschSensorID id, char tag)
{
    instance.sensor.onResultEvent(id, on_xyz, (void *)(intptr_t)tag);
    if (instance.sensor.configure(id, REC_HZ, 0)) return true;
    instance.sensor.removeResultEvent(id, on_xyz);
    return false;
}

static void sensor_off(SensorBHI260AP::BoschSensorID id)
{
    instance.sensor.configure(id, 0, 0);
    instance.sensor.removeResultEvent(id, on_xyz);
}

static void sensors_start()
{
    s_accel_on = sensor_on(SensorBHI260AP::ACCEL_CORRECTED, 'A');
    if (!s_accel_on) Serial.println("[fliprec] ACCEL_CORRECTED not available");
    // Gyro: shared stream, only held; our callback just listens to it.
    clock_gyro_hold(true);
    s_gyro_on = instance.sensor.onResultEvent(SensorBHI260AP::GYRO_CORRECTED, on_xyz, (void *)(intptr_t)'G');
    Serial.printf("[fliprec] gyro=corrected (shared)%s\n", s_gyro_on ? "" : " (FAILED)");
    clock_accel_hold(true);
    s_p_have = false;
}

static void sensors_stop()
{
    if (s_accel_on) sensor_off(SensorBHI260AP::ACCEL_CORRECTED);
    if (s_gyro_on)  instance.sensor.removeResultEvent(SensorBHI260AP::GYRO_CORRECTED, on_xyz);
    clock_gyro_hold(false);
    s_accel_on = s_gyro_on = false;
    clock_accel_hold(false);
}

// ---- segments / UI ----------------------------------------------------------

static void buzz2_cb(lv_timer_t *) { instance.vibrator(); }

static void buzz(bool twice)
{
    instance.vibrator();
    if (twice) {
        lv_timer_t *t = lv_timer_create(buzz2_cb, 220, NULL);
        lv_timer_set_repeat_count(t, 1);
    }
}

static void paint_buttons()
{
    for (int i = 0; i < LBL_COUNT; i++)
        lv_obj_set_style_bg_color(s_btn[i], i == s_cur ? ARGUS_ACCENT : BTN_IDLE, LV_PART_MAIN);
}

static void seg_close()
{
    if (s_cur < 0) return;
    rec_line("E,%lu,%d\n", (unsigned long)millis(), s_seg);
    Serial.printf("[fliprec] seg %d %s end\n", s_seg, kTag[s_cur]);
    s_cur = -1;
}

static void seg_open(int lbl)
{
    s_seg++;
    s_cur = lbl;
    rec_line("S,%lu,%d,%s\n", (unsigned long)millis(), s_seg, kTag[lbl]);
    Serial.printf("[fliprec] seg %d %s start\n", s_seg, kTag[lbl]);
}

static void on_label(lv_event_t *e)
{
    int lbl = (int)(intptr_t)lv_event_get_user_data(e);
    if (lbl == s_cur) { seg_close(); buzz(true); }
    else              { seg_close(); seg_open(lbl); buzz(false); }
    paint_buttons();
}

static void update_status()
{
    if (!s_status) return;
    uint32_t sec = (millis() - s_open_ms) / 1000;
    char buf[96];
    if (!s_file_ok) {
        snprintf(buf, sizeof(buf), "NO SD - not recording");
    } else {
        snprintf(buf, sizeof(buf), "%s  #%d   %02lu:%02lu   %.1f KB",
                 s_cur >= 0 ? kTag[s_cur] : "-", s_seg,
                 (unsigned long)(sec / 60), (unsigned long)(sec % 60),
                 (s_bytes + s_len) / 1024.0f);
    }
    lv_label_set_text(s_status, buf);
}

static void on_tick(lv_timer_t *)
{
    float x, y, z;
    if (clock_accel_get(&x, &y, &z) &&
        (!s_p_have || x != s_px || y != s_py || z != s_pz)) {
        s_px = x; s_py = y; s_pz = z; s_p_have = true;
        rec_line("P,%lu,%.4f,%.4f,%.4f\n", (unsigned long)millis(), x, y, z);
    }
    uint32_t now = millis();
    if (now - s_flush_ms >= FLUSH_MS)   { s_flush_ms = now; rec_flush(); }
    if (now - s_status_ms >= STATUS_MS) { s_status_ms = now; update_status(); }
}

static void on_unload(lv_event_t *)
{
    seg_close();
    sensors_stop();
    rec_close();
    ui_keep_awake(false);
    if (s_timer) { lv_timer_del(s_timer); s_timer = nullptr; }
    paint_buttons();
}

static void on_gesture(lv_event_t *e)
{
    lv_indev_t *indev = lv_event_get_indev(e);
    if (lv_indev_get_gesture_dir(indev) == LV_DIR_RIGHT) screen_return_to(s_return);
}

static void build()
{
    screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(screen);
    lv_obj_set_style_text_font(title, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_color(title, NG, LV_PART_MAIN);
    lv_obj_set_style_text_letter_space(title, 3, LV_PART_MAIN);
    lv_label_set_text(title, "FLIP REC");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 22);

    // Four full-width buttons, one under another.
    const int BW = 370, BH = 82, GAP = 12, Y0 = 64;
    for (int i = 0; i < LBL_COUNT; i++) {
        lv_obj_t *b = lv_obj_create(screen);
        lv_obj_remove_style_all(b);
        lv_obj_set_size(b, BW, BH);
        lv_obj_set_style_radius(b, 18, LV_PART_MAIN);
        lv_obj_set_style_bg_color(b, BTN_IDLE, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_align(b, LV_ALIGN_TOP_MID, 0, Y0 + i * (BH + GAP));
        lv_obj_add_event_cb(b, on_label, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *l = lv_label_create(b);
        lv_obj_set_style_text_font(l, theme_text_font(28), LV_PART_MAIN);
        lv_obj_set_style_text_color(l, NW, LV_PART_MAIN);
        lv_label_set_text(l, kText[i]);
        lv_obj_center(l);
        s_btn[i] = b;
    }

    s_status = lv_label_create(screen);
    lv_obj_set_style_text_font(s_status, theme_text_font(20), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_status, NW, LV_PART_MAIN);
    lv_label_set_text(s_status, "");
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, Y0 + LBL_COUNT * (BH + GAP) + 10);

    lv_obj_add_event_cb(screen, on_gesture, LV_EVENT_GESTURE, NULL);
    lv_obj_add_event_cb(screen, on_unload, LV_EVENT_SCREEN_UNLOAD_START, NULL);
}

void flip_rec_screen_show()
{
    if (!screen) build();

    lv_obj_t *from = lv_screen_active();
    if (from == screen) return;       // already recording
    s_return = from;

    s_seg = 0;
    s_cur = -1;
    s_open_ms = s_flush_ms = s_status_ms = millis();
    sensors_start();                  // first, so the header knows the gyro source
    rec_open();
    ui_keep_awake(true);
    if (!s_timer) s_timer = lv_timer_create(on_tick, POLL_MS, NULL);
    paint_buttons();
    update_status();

    lv_scr_load(screen);
}

bool flip_rec_screen_is_active() { return lv_screen_active() == screen; }
