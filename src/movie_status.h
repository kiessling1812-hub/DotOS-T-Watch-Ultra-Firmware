// movie_status.h - parse Home HQ's /movies/status reply for the Movie Sync screen:
//   state|name|percent|done_gb|total_gb|mb_per_s|minutes_left|queued
//   e.g. "copy|Dune Part Two (2024)|45|1.20|2.65|8.3|3|2"
// Header-only and hardware-free, covered by the host tests (test/test_movie_status.cpp).
#pragma once
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum MovieState { MOVIE_IDLE = 0, MOVIE_COPY, MOVIE_DONE, MOVIE_NOSPACE, MOVIE_LOST };

struct MovieStatus {
    MovieState state;
    char  name[96];          // UTF-8, up to 40 characters from HQ
    int   percent;           // 0..100
    float done_gb, total_gb, mb_per_s;
    int   minutes_left;
    int   queued;            // more files waiting after this one
};

static inline bool movie_parse_long(const char *s, long lo, long hi, long *out)
{
    char *end = nullptr;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || v < lo || v > hi) return false;
    *out = v;
    return true;
}

static inline bool movie_parse_num(const char *s, float *out)
{
    char *end = nullptr;
    double v = strtod(s, &end);
    if (end == s || *end != '\0' || !(v >= 0) || v > 1e6) return false;
    *out = (float)v;
    return true;
}

// True and *out filled for a well-formed reply; false (and *out untouched) for
// anything else: empty, an error text, JSON, wrong field count, bad numbers.
static inline bool movie_parse_status(const char *s, MovieStatus *out)
{
    if (!s) return false;
    char buf[256];
    size_t n = strlen(s);
    if (n == 0 || n >= sizeof buf) return false;
    memcpy(buf, s, n + 1);
    while (n > 0 && isspace((unsigned char)buf[n - 1])) buf[--n] = '\0';

    char *f[8];
    int k = 0;
    f[k++] = buf;
    for (char *p = buf; *p; p++) {
        if (*p != '|') continue;
        if (k == 8) return false;
        *p = '\0';
        f[k++] = p + 1;
    }
    if (k != 8) return false;

    MovieStatus m;
    memset(&m, 0, sizeof m);
    if      (strcmp(f[0], "idle") == 0)    m.state = MOVIE_IDLE;
    else if (strcmp(f[0], "copy") == 0)    m.state = MOVIE_COPY;
    else if (strcmp(f[0], "done") == 0)    m.state = MOVIE_DONE;
    else if (strcmp(f[0], "nospace") == 0) m.state = MOVIE_NOSPACE;
    else if (strcmp(f[0], "lost") == 0)    m.state = MOVIE_LOST;
    else return false;
    snprintf(m.name, sizeof m.name, "%s", f[1]);

    long pct, left, queued;
    if (!movie_parse_long(f[2], 0, 100, &pct) || !movie_parse_num(f[3], &m.done_gb) ||
        !movie_parse_num(f[4], &m.total_gb) || !movie_parse_num(f[5], &m.mb_per_s) ||
        !movie_parse_long(f[6], 0, 100000, &left) || !movie_parse_long(f[7], 0, 100000, &queued))
        return false;
    m.percent      = (int)pct;
    m.minutes_left = (int)left;
    m.queued       = (int)queued;
    *out = m;
    return true;
}
