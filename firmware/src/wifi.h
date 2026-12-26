// Wi-Fi manager: station (credentials from settings, NVS; optional backup
// network) plus a setup access point when there is no Wi-Fi configured or the
// configured network did not connect within 30 s. The AP is open, SSID
// "ESP32 airprint wifi config", IP 192.168.4.1, with a DNS responder that
// points every name at 192.168.4.1 (captive portal; the HTTP page lives in
// maint.c). While connected the AP can also be opened on demand (pairing
// mode, 10 min, keeps the station) to enter new credentials.
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

// Starts the station / setup AP state machine in the background.
esp_err_t wifi_start(void);

bool wifi_connected(void);
bool wifi_ap_active(void);
// True while the on-demand pairing AP is up (auto-closes; the station stays).
bool wifi_pairing(void);
// The station's IPv4 address as text; false (and "") while not connected.
bool wifi_get_ip(char *buf, size_t n);
// Signal of the access point in dBm, 0 when unknown.
int wifi_rssi(void);
// SSID the station is actually associated with ("" while not connected).
void wifi_current_ssid(char *buf, size_t n);
// Station MAC as "AA:BB:CC:DD:EE:FF".
void wifi_mac(char *buf, size_t n);

// Updates the station's DHCP host name at runtime (after settings changed).
void wifi_set_hostname(const char *hostname);

// Scanning (2.4 GHz only). Returns a JSON array [{"ssid","rssi","enc"}], or -1.
int wifi_scan_json(char *buf, size_t n);

// Tries new credentials now (blocks up to ~25 s): 0 = connected and saved;
// on failure the previous credentials are restored and *err explains why.
// While the setup AP is active the caller may keep it up until it has sent
// its response and then call wifi_ap_stop_after().
int wifi_set_credentials(const char *ssid, const char *pass, char *err, size_t errn);

// Asks the manager to drop the setup AP `ms` from now (only while connected
// as a station; no-op otherwise).
void wifi_ap_stop_after(int ms);

// Opens the setup AP on demand to change Wi-Fi without losing the current
// network (closes after 10 min, or a few seconds after new credentials
// succeed). 0 = AP up, -1 = AP could not start, -2 = no Wi-Fi configured yet
// (the setup AP is the only mode then).
int wifi_start_pairing(void);
