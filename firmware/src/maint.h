// Web maintenance UI + JSON API for the ESP32 AirPrint print server.
//
// Served through the AirPrint HTTP server (port 80): the page at "/" and the
// API under /api/*. While the setup AP is active every request whose Host is
// not this device is redirected to http://192.168.4.1/ (captive portal).
#pragma once

#include <stdbool.h>

#include "airprint.h"

// Installs the on-chip temperature sensor (ESP32-S3 internal, die temperature).
void maint_init(void);

bool maint_http(airprint_http_t *h, const char *method, const char *path);
