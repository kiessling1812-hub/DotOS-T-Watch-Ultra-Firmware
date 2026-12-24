#pragma once
#include <lvgl.h>

void timer_screen_create();
void timer_screen_show();
bool timer_screen_is_active();

// True while a countdown is actively ticking (TS_RUNNING). False when
// paused, expired, or idle. The clock-screen indicator only lights up
// for the actively-running state to match the user's mental model of
// "the timer is running."
bool timer_is_running();

// Countdown left and the total it started from (ms), for the Always On face.
// False unless a countdown is running (paused / idle / expired: false).
bool timer_progress(uint32_t *left_ms, uint32_t *total_ms);
