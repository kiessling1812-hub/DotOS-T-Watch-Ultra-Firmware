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

// Timer arc for the Always On face, drawn with n dots: lit dots (share of time
// left; in the last minute n dots = 60 s), the number to show (minutes, or
// seconds in the last minute) and whether it is the last minute.
// False unless a countdown is running (paused / idle / expired: false).
bool timer_arc_state(int n, int *lit, int *num, bool *last);
