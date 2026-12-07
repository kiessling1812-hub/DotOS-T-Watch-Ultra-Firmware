#pragma once
#include <stdbool.h>

// HTTP Requests app: a list of saved requests read from
// /HttpRequests/requests.txt on the SD card. Tapping a row briefly pauses
// phone notifications (WiFi and BLE cannot run at once), joins the configured
// WiFi, sends the request, shows the HTTP status, then turns WiFi off and
// brings notifications back.
void http_requests_create();
void http_requests_show();
bool http_requests_is_active();
// Run one request with the full-screen animation from outside the app
// (e.g. NFC quick scan). return_to_clock: after the verdict go to the clock.
void http_requests_run(const char *name, const char *method, const char *url,
                       bool return_to_clock);