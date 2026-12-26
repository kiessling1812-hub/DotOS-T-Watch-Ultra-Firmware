// test_movie_status.cpp - host tests for the /movies/status parser (src/movie_status.h).
#include "wl_test.h"
#include "movie_status.h"

WL_TEST(movie_status_parses_a_copy_line) {
  MovieStatus m;
  WL_CHECK(movie_parse_status("copy|Dune Part Two (2024)|45|1.20|2.65|8.3|3|2\n", &m));
  WL_CHECK_EQ((int)m.state, (int)MOVIE_COPY);
  WL_CHECK(strcmp(m.name, "Dune Part Two (2024)") == 0);
  WL_CHECK_EQ(m.percent, 45);
  WL_CHECK(m.total_gb > 2.64f && m.total_gb < 2.66f);
  WL_CHECK(m.mb_per_s > 8.29f && m.mb_per_s < 8.31f);
  WL_CHECK_EQ(m.minutes_left, 3);
  WL_CHECK_EQ(m.queued, 2);
}

WL_TEST(movie_status_parses_other_states) {
  MovieStatus m;
  WL_CHECK(movie_parse_status("idle|-|0|0|0|0|0|0", &m));
  WL_CHECK_EQ((int)m.state, (int)MOVIE_IDLE);
  WL_CHECK(movie_parse_status("done|X|100|2.65|2.65|0.0|0|0", &m));
  WL_CHECK_EQ((int)m.state, (int)MOVIE_DONE);
  WL_CHECK(movie_parse_status("nospace|X|0|0.00|9.10|0.0|0|1", &m));
  WL_CHECK_EQ((int)m.state, (int)MOVIE_NOSPACE);
  WL_CHECK(movie_parse_status("lost|X|7|0.38|5.18|0.0|0|0", &m));
  WL_CHECK_EQ((int)m.state, (int)MOVIE_LOST);
}

WL_TEST(movie_status_rejects_junk) {
  MovieStatus m;
  m.percent = 77;
  WL_CHECK(!movie_parse_status(nullptr, &m));
  WL_CHECK(!movie_parse_status("", &m));
  WL_CHECK(!movie_parse_status("{\"detail\":\"bad token\"}", &m));
  WL_CHECK(!movie_parse_status("copy|X|45|1.20|2.65|8.3|3", &m));       // 7 fields
  WL_CHECK(!movie_parse_status("copy|X|45|1.20|2.65|8.3|3|2|9", &m));   // 9 fields
  WL_CHECK(!movie_parse_status("copy|X|101|1.20|2.65|8.3|3|2", &m));    // percent > 100
  WL_CHECK(!movie_parse_status("copy|X|4x|1.20|2.65|8.3|3|2", &m));
  WL_CHECK(!movie_parse_status("busy|X|45|1.20|2.65|8.3|3|2", &m));     // unknown state
  WL_CHECK(!movie_parse_status("copy|X|45|-1|2.65|8.3|3|2", &m));       // negative GB
  WL_CHECK_EQ(m.percent, 77);                                           // untouched
}
