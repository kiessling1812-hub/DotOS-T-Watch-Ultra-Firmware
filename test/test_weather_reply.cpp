// test_weather_reply.cpp - host tests for the /weather reply parser (src/weather_reply.h).
#include "wl_test.h"
#include "weather_reply.h"

WL_TEST(weather_reply_accepts_whole_degrees) {
  int32_t t = 99;
  WL_CHECK(weather_parse_reply("-3", &t));     WL_CHECK_EQ(t, -3);
  WL_CHECK(weather_parse_reply(" 12\n", &t));  WL_CHECK_EQ(t, 12);
  WL_CHECK(weather_parse_reply("0", &t));      WL_CHECK_EQ(t, 0);
}

WL_TEST(weather_reply_rejects_errors_and_junk) {
  int32_t t = 7;
  WL_CHECK(!weather_parse_reply("", &t));
  WL_CHECK(!weather_parse_reply("weather: timeout", &t));
  WL_CHECK(!weather_parse_reply("3.5", &t));
  WL_CHECK(!weather_parse_reply("{\"detail\":\"bad token\"}", &t));
  WL_CHECK(!weather_parse_reply("150", &t));
  WL_CHECK(!weather_parse_reply(nullptr, &t));
  WL_CHECK_EQ(t, 7);                           // untouched on failure
}
