// weather_reply.h - parse Home HQ's /weather reply: a whole number of degrees C
// as plain text, e.g. "-3". Header-only and hardware-free, so it is covered by
// the host tests (test/test_weather_reply.cpp).
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <ctype.h>

// True and *out set for a sane reply ("-3", " 12\n"); false for anything else
// (empty, "weather: timeout", "3.5", out of -90..60).
static inline bool weather_parse_reply(const char *s, int32_t *out)
{
    if (!s) return false;
    while (isspace((unsigned char)*s)) s++;
    char *end = nullptr;
    long v = strtol(s, &end, 10);
    if (end == s) return false;
    while (isspace((unsigned char)*end)) end++;
    if (*end != '\0' || v < -90 || v > 60) return false;
    *out = (int32_t)v;
    return true;
}
