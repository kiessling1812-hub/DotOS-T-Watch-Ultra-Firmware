#pragma once
// dot_draw.h - dot-matrix drawing shared by the Dot face, the Always On face
// and the Timer screen: the HH:MM raster geometry, the disc stamper and the
// timer arc along the top corners.
#include <math.h>
#include <stdint.h>
#include <lvgl.h>
#include "dot_font_5x7.h"

// Dot-matrix time raster geometry, in the native 410x502 face space straight
// from docs/dotface/dotface_final.svg. The raster is an ARGB8888 image (exact
// colours, no RGB565 byte-swap surprises on the strict palette) that covers the
// HH:MM block; only lit dots are opaque, the rest stays transparent so the face
// background shows through.
static constexpr int   DOT_TIME_X    = 44;      // raster origin on the face
static constexpr int   DOT_TIME_Y    = 184;
static constexpr int   DOT_TIME_W    = 308;     // covers x 44..352
static constexpr int   DOT_TIME_H    = 96;      // covers y 184..280
static constexpr int   DOT_CELL      = 14;      // grid pitch
static constexpr int   DOT_ROW_Y0    = 190;     // top-row centre y
static constexpr float DOT_DIGIT_X[4] = { 50.0f, 119.44f, 220.24f, 289.68f };
static constexpr float DOT_COLON_X   = 197.84f;
static constexpr int   DOT_COLON_Y0  = 218;
static constexpr int   DOT_COLON_Y1  = 246;
static constexpr float DOT_R         = 5.2f;    // digit dot radius
static constexpr float DOT_COLON_R   = 4.42f;   // colon dot radius

// Stamp one filled anti-aliasing-free disc into an ARGB8888 buffer. Centre is
// in raster-local pixels; out-of-range pixels are skipped.
static inline void dot_plot_disc(uint32_t *buf, int w, int h,
                                 float cx, float cy, float r, uint32_t argb)
{
    int x0 = (int)floorf(cx - r), x1 = (int)ceilf(cx + r);
    int y0 = (int)floorf(cy - r), y1 = (int)ceilf(cy + r);
    float r2 = r * r;
    for (int y = y0; y <= y1; y++) {
        if (y < 0 || y >= h) continue;
        for (int x = x0; x <= x1; x++) {
            if (x < 0 || x >= w) continue;
            float dx = (float)x + 0.5f - cx;
            float dy = (float)y + 0.5f - cy;
            if (dx * dx + dy * dy <= r2) buf[y * w + x] = argb;
        }
    }
}

// ---- Timer arc: dots up the left side, over the top corners, down the right --
// Used by the Always On face and the Timer screen, so both look the same.
static constexpr int      DOT_TARC_N     = 36;
static constexpr int      DOT_TARC_INSET = 30;    // inside the AOD battery line (inset 14)
static constexpr int      DOT_TARC_R     = 86;    // corner radius
static constexpr int      DOT_TARC_YMAX  = 118;   // arc ends on both sides, above the time
static constexpr uint32_t DOT_TARC_CYAN  = 0x5AB4C8;
static constexpr uint32_t DOT_TARC_AMBER = 0xD9A030;   // last minute
static constexpr uint32_t DOT_TARC_DIM   = 0x2A2A2A;   // time already gone

// Centre of dot k (0 = bottom of the left side, N-1 = bottom of the right side).
static inline void dot_tarc_xy(int k, float *x, float *y)
{
    const float W  = (float)lv_display_get_horizontal_resolution(NULL);
    const float i  = DOT_TARC_INSET, r = DOT_TARC_R;
    const float L1 = DOT_TARC_YMAX - (i + r), A = (float)M_PI_2 * r, L2 = W - 2 * i - 2 * r;
    float s = (2 * L1 + 2 * A + L2) * k / (DOT_TARC_N - 1);
    if (s < L1) { *x = i; *y = DOT_TARC_YMAX - s; return; }
    s -= L1;
    if (s < A) { float a = (float)M_PI + s / r; *x = i + r + r * cosf(a); *y = i + r + r * sinf(a); return; }
    s -= A;
    if (s < L2) { *x = i + r + s; *y = i; return; }
    s -= L2;
    if (s < A) { float a = 1.5f * (float)M_PI + s / r; *x = W - i - r + r * cosf(a); *y = i + r + r * sinf(a); return; }
    s -= A;
    *x = W - i; *y = i + r + s;
}
