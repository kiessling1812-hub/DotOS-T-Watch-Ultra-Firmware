// weather.h - outdoor temperature for the Always On face, fetched from Home HQ
// (GET {hq}/weather?token=&lat=&lon=) about once an hour over the home WiFi.
#pragma once
#include <stdint.h>

// Call from the 1 Hz loop. allowed = a good moment (panel off / AOD and the AOD
// option on); has_loc + lat/lon = the last saved GPS fix.
// Returns true when a new value has just arrived (redraw the face).
bool weather_tick(bool allowed, bool has_loc, float lat, float lon);

// Latest temperature in whole degrees C, if fetched within the last 3 hours.
bool weather_temp_c(int32_t *out);
