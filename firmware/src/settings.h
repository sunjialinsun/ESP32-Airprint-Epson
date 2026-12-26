// Persistent settings (NVS namespace "maint"): Wi-Fi credentials (primary and
// optional backup), the AirPrint service name, the host name and an optional
// management PIN ("" = no PIN, nothing is checked). Compiled-in defaults come
// from .env (local_config.h); once anything is saved in NVS the NVS values
// win, also when the user cleared the Wi-Fi (have=1, ssid="" means "no Wi-Fi,
// stay in the setup AP").
#pragma once

#include <stdbool.h>
#include <stddef.h>

// Setup access point (no password) started when there is no Wi-Fi configured
// or the configured network did not connect within 30 s.
#define SETTINGS_AP_SSID "ESP32 airprint wifi config"

// Initialises NVS and loads the settings (defaults when NVS has none).
void settings_init(void);

const char *settings_wifi_ssid(void);
const char *settings_wifi_pass(void);
const char *settings_backup_ssid(void);
const char *settings_backup_pass(void);
const char *settings_service_name(void);
const char *settings_hostname(void);
// Management PIN, "" when not set (then no request checks it).
const char *settings_pin(void);

// Validates and persists Wi-Fi credentials (ssid may be "" = no Wi-Fi).
bool settings_set_wifi(const char *ssid, const char *pass);
// Optional backup network (ssid "" = none). Same limits as the primary.
bool settings_set_wifi_backup(const char *ssid, const char *pass);

// 0 ok; -1 invalid host name; -2 invalid service name; -3 NVS error.
int settings_set_names(const char *service, const char *host);
// Back to the compiled-in defaults (the other settings stay).
bool settings_reset_names(void);

bool settings_valid_hostname(const char *host);
bool settings_valid_service_name(const char *name);
// 4-8 digits.
bool settings_valid_pin(const char *pin);
// pin "" clears it. False on invalid PIN or NVS error.
bool settings_set_pin(const char *pin);

// Erases the whole namespace; call settings_init() again (or reboot).
void settings_clear_all(void);
