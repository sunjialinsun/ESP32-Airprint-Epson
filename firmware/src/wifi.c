#include "wifi.h"

#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "settings.h"

static const char *TAG = "wifi_mgr";
#define AP_TIMEOUT_US (30 * 1000 * 1000LL)
#define CONNECT_TIMEOUT_MS 25000
#define FAILOVER_US (9 * 1000 * 1000LL)         // try the other network after this long offline
#define TRIAL_MS 15000                          // a weak-signal switch gets this long
#define PAIRING_TIMEOUT_US (10 * 60 * 1000 * 1000LL)
#define WEAK_RSSI (-85)                         // dBm: below this the other network is tried
#define BIT_GOT_IP BIT0

static volatile bool s_connected;
static volatile bool s_ap_active;
static volatile bool s_testing;      // a credential trial owns the station
static volatile bool s_pairing;      // the AP was opened on demand (10 min)
static bool s_sta_enabled;           // credentials are set (or being tried)
static int s_cand;                   // candidate on the STA: 0 primary, 1 backup
static char s_cur_ssid[33];          // SSID configured on the STA (last applied)
static EventGroupHandle_t s_eg;
static esp_netif_t *s_sta_netif;
static esp_netif_t *s_ap_netif;
static volatile int s_last_reason;
static volatile int64_t s_ap_stop_at;   // esp_timer time (us); 0 = do not stop
static volatile int64_t s_pairing_until;
static int64_t s_discon_since;          // offline since (mgr task only)
static int64_t s_trial_bad_until[2];    // weak-signal trials skipped until (mgr task only)
static int s_weak_ticks;
static bool s_dns_started;

// ---- small helpers --------------------------------------------------------
static void cfg_from(const char *ssid, const char *pass, wifi_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    strncpy((char *)cfg->sta.ssid, ssid, sizeof(cfg->sta.ssid));
    strncpy((char *)cfg->sta.password, pass, sizeof(cfg->sta.password));
    cfg->sta.threshold.authmode = strlen(pass) ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    cfg->sta.pmf_cfg.capable = true;
}

static bool candidate_get(int idx, char *ssid, size_t sn, char *pass, size_t pn)
{
    const char *s = idx == 0 ? settings_wifi_ssid() : settings_backup_ssid();
    const char *p = idx == 0 ? settings_wifi_pass() : settings_backup_pass();
    if (!s || !s[0])
        return false;
    snprintf(ssid, sn, "%s", s);
    snprintf(pass, pn, "%s", p ? p : "");
    return true;
}

// Points the station at a candidate (the caller connects).
static bool apply_candidate(int idx)
{
    char ssid[33], pass[65];
    if (!candidate_get(idx, ssid, sizeof(ssid), pass, sizeof(pass)))
        return false;
    wifi_config_t cfg;
    cfg_from(ssid, pass, &cfg);
    if (esp_wifi_set_config(WIFI_IF_STA, &cfg) != ESP_OK)
        return false;
    s_cand = idx;
    snprintf(s_cur_ssid, sizeof(s_cur_ssid), "%s", ssid);
    s_sta_enabled = true;
    return true;
}

static const char *reason_text(int r)
{
    switch (r) {
    case 2: case 15: case 16: case 204: return "认证失败（密码错误？）";
    case 201: return "找不到该 Wi-Fi（SSID 不存在或不是 2.4GHz）";
    case 203: return "通信超时";
    default: return "连接失败";
    }
}

// ---- captive DNS: every A query -> 192.168.4.1 ------------------------------
static void dns_task(void *arg)
{
    (void)arg;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        ESP_LOGE(TAG, "dns socket failed");
        vTaskDelete(NULL);
        return;
    }
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(53);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        ESP_LOGE(TAG, "dns bind failed");
        close(fd);
        vTaskDelete(NULL);
        return;
    }
    uint8_t buf[512];
    for (;;) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(fd, &rf);
        struct timeval tv = {0, 300000};
        if (select(fd + 1, &rf, NULL, NULL, &tv) <= 0)
            continue;
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        int n = recvfrom(fd, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
        if (n < 12 || (buf[2] & 0x80) || buf[4] != 0 || buf[5] != 1)
            continue;
        // walk the QNAME labels
        int q = 12;
        bool ok = false;
        while (q < n) {
            uint8_t l = buf[q];
            if (l == 0) {
                q++;
                ok = true;
                break;
            }
            if (l & 0xC0)       // compressed name in a query: not expected
                break;
            q += 1 + l;
        }
        if (!ok || q + 4 > n)
            continue;
        int qlen = (q + 4) - 12;
        uint16_t qtype = (uint16_t)((buf[q] << 8) | buf[q + 1]);
        uint8_t out[600];
        memcpy(out, buf, 12);
        out[2] = 0x81;          // response, recursion available, no error
        out[3] = 0x80;
        out[4] = 0; out[5] = 1; // QDCOUNT = 1
        memcpy(out + 12, buf + 12, (size_t)qlen);
        int len = 12 + qlen;
        if (qtype == 1) {       // A -> 192.168.4.1
            static const uint8_t ans[] = {
                0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01,
                0x00, 0x00, 0x00, 0x3C, 0x00, 0x04, 192, 168, 4, 1,
            };
            out[6] = 0; out[7] = 1;
            memcpy(out + len, ans, sizeof(ans));
            len += (int)sizeof(ans);
        } else {                // AAAA etc.: empty answer, client falls back to A
            out[6] = 0; out[7] = 0;
        }
        sendto(fd, out, (size_t)len, 0, (struct sockaddr *)&from, fl);
    }
}

// ---- setup AP ---------------------------------------------------------------
static void stop_ap(void)
{
    if (!s_ap_active)
        return;
    s_ap_active = false;
    s_ap_stop_at = 0;
    s_pairing = false;
    s_pairing_until = 0;
    esp_wifi_set_mode(WIFI_MODE_STA);
    ESP_LOGI(TAG, "setup AP stopped");
}

static void start_ap(void)
{
    if (s_ap_active)
        return;
    wifi_config_t apc;
    memset(&apc, 0, sizeof(apc));
    strncpy((char *)apc.ap.ssid, SETTINGS_AP_SSID, sizeof(apc.ap.ssid) - 1);
    apc.ap.ssid_len = (uint8_t)strlen(SETTINGS_AP_SSID);
    apc.ap.channel = 1;
    apc.ap.authmode = WIFI_AUTH_OPEN;
    apc.ap.max_connection = 4;
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK)
        err = esp_wifi_set_config(WIFI_IF_AP, &apc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "cannot start setup AP: %s", esp_err_to_name(err));
        return;
    }
    s_ap_active = true;
    // DHCP server: offer this AP as DNS so every name resolves to 192.168.4.1
    if (s_ap_netif) {
        uint8_t offer = 0x02;   // OFFER_DNS
        esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer, sizeof(offer));
        esp_netif_dns_info_t dns;
        memset(&dns, 0, sizeof(dns));
        dns.ip.type = ESP_IPADDR_TYPE_V4;
        IP4_ADDR(&dns.ip.u_addr.ip4, 192, 168, 4, 1);
        esp_netif_set_dns_info(s_ap_netif, ESP_NETIF_DNS_MAIN, &dns);
    }
    if (!s_dns_started) {
        s_dns_started = true;
        xTaskCreate(dns_task, "dns_hijack", 3072, NULL, 4, NULL);
    }
    ESP_LOGI(TAG, "setup AP \"%s\" (open) at http://192.168.4.1/", SETTINGS_AP_SSID);
}

// ---- event handlers -----------------------------------------------------------
static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_sta_enabled && !s_testing)
            esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        s_connected = false;
        if (d)
            s_last_reason = d->reason;
        if (!s_testing && s_sta_enabled)
            esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "connected \"%s\", IP " IPSTR, s_cur_ssid, IP2STR(&e->ip_info.ip));
        s_connected = true;
        s_last_reason = 0;
        xEventGroupSetBits(s_eg, BIT_GOT_IP);
        if (s_ap_active && !s_pairing)
            s_ap_stop_at = esp_timer_get_time() + 2000 * 1000LL;
    }
}

// Weak-signal switch to the other configured network; rolls back on failure.
static void trial_switch(int other)
{
    char ssid[33], pass[65];
    if (!candidate_get(other, ssid, sizeof(ssid), pass, sizeof(pass)))
        return;
    int prev = s_cand;
    char prev_ssid[33], prev_pass[65];
    if (!candidate_get(prev, prev_ssid, sizeof(prev_ssid), prev_pass, sizeof(prev_pass)))
        return;
    ESP_LOGI(TAG, "signal weak (%d dBm), trying %s Wi-Fi \"%s\"", wifi_rssi(), other ? "backup" : "primary", ssid);
    s_testing = true;
    xEventGroupClearBits(s_eg, BIT_GOT_IP);
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(200));
    wifi_config_t cfg;
    cfg_from(ssid, pass, &cfg);
    esp_wifi_set_config(WIFI_IF_STA, &cfg);
    esp_wifi_connect();
    EventBits_t bits = xEventGroupWaitBits(s_eg, BIT_GOT_IP, pdTRUE, pdFALSE, pdMS_TO_TICKS(TRIAL_MS));
    if (bits & BIT_GOT_IP) {
        s_cand = other;
        snprintf(s_cur_ssid, sizeof(s_cur_ssid), "%s", ssid);
        s_trial_bad_until[prev] = esp_timer_get_time() + 600 * 1000000LL;
        ESP_LOGI(TAG, "switched to %s Wi-Fi \"%s\"", other ? "backup" : "primary", ssid);
        s_testing = false;
        return;
    }
    ESP_LOGW(TAG, "switch to \"%s\" failed, going back", ssid);
    s_trial_bad_until[other] = esp_timer_get_time() + 300 * 1000000LL;
    xEventGroupClearBits(s_eg, BIT_GOT_IP);
    wifi_config_t oc;
    cfg_from(prev_ssid, prev_pass, &oc);
    esp_wifi_set_config(WIFI_IF_STA, &oc);
    esp_wifi_connect();
    xEventGroupWaitBits(s_eg, BIT_GOT_IP, pdTRUE, pdFALSE, pdMS_TO_TICKS(10000));
    s_testing = false;
}

// ---- manager task -------------------------------------------------------------
// * pairing AP closes after 10 min (if the station is still connected);
// * the setup AP closes a few seconds after the station gets an address;
// * offline: retries the same network, after FAILOVER_US the other one;
//   no connection within 30 s of boot -> setup AP;
// * connected but weak for ~20 s: tries the other configured network once.
static void mgr_task(void *arg)
{
    (void)arg;
    const int64_t t0 = esp_timer_get_time();
    bool auto_ap = false;
    int tick = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        int64_t now = esp_timer_get_time();
        if (s_ap_active && s_pairing && s_pairing_until && now >= s_pairing_until) {
            if (s_connected) {
                ESP_LOGW(TAG, "pairing AP timed out, closing");
                stop_ap();
            } else {
                s_pairing_until = now + PAIRING_TIMEOUT_US;     // station still down: keep it for another round
            }
        }
        int64_t at = s_ap_stop_at;
        if (s_ap_active && s_connected && at && now >= at)
            stop_ap();
        if (++tick < 10)        // 1 s resolution for the rest
            continue;
        tick = 0;
        if (!s_connected && !s_testing && s_sta_enabled) {
            if (!s_discon_since)
                s_discon_since = now;
            if (!s_ap_active && !auto_ap && now - t0 > AP_TIMEOUT_US) {
                auto_ap = true;
                ESP_LOGW(TAG, "no connection within 30 s, starting setup AP");
                start_ap();
            }
            if (now - s_discon_since > FAILOVER_US) {
                int other = 1 - s_cand;
                if (apply_candidate(other)) {
                    ESP_LOGI(TAG, "trying %s Wi-Fi \"%s\"", other ? "backup" : "primary", s_cur_ssid);
                    esp_wifi_connect();
                    s_discon_since = now;
                }
            }
        } else if (s_connected && !s_testing) {
            s_discon_since = 0;
            if (!s_ap_active) {
                int rssi = wifi_rssi();
                if (rssi && rssi < WEAK_RSSI)
                    s_weak_ticks++;
                else
                    s_weak_ticks = 0;
                if (s_weak_ticks >= 4) {
                    s_weak_ticks = 0;
                    int other = 1 - s_cand;
                    if (now >= s_trial_bad_until[other])
                        trial_switch(other);
                }
            } else {
                s_weak_ticks = 0;
            }
        } else if (!s_testing) {
            s_discon_since = 0;
            s_weak_ticks = 0;
        }
    }
}

esp_err_t wifi_start(void)
{
    if (esp_netif_init() != ESP_OK)
        return ESP_FAIL;
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
        return err;
    s_eg = xEventGroupCreate();
    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif = esp_netif_create_default_wifi_ap();
    if (!s_sta_netif || !s_ap_netif || !s_eg)
        return ESP_FAIL;
    esp_netif_set_hostname(s_sta_netif, settings_hostname());

    // the driver's own info logs include the SSID; keep warnings only
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set("wifi_init", ESP_LOG_WARN);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&init) != ESP_OK)
        return ESP_FAIL;
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);

    // the primary network, else the backup one
    s_sta_enabled = false;
    int first = settings_wifi_ssid()[0] ? 0 : settings_backup_ssid()[0] ? 1 : -1;
    esp_wifi_set_mode(WIFI_MODE_STA);
    if (first >= 0)
        apply_candidate(first);
    // no modem sleep: a sleeping station answers mDNS / IPP slowly
    esp_wifi_set_ps(WIFI_PS_NONE);
    if (esp_wifi_start() != ESP_OK)
        return ESP_FAIL;

    // real wall clock for IPP date-time attributes
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    esp_netif_sntp_init(&sntp);

    xTaskCreate(mgr_task, "wifi_mgr", 3072, NULL, 4, NULL);
    if (s_sta_enabled) {
        ESP_LOGI(TAG, "connecting to \"%s\" (%s)%s as %s", s_cur_ssid, first == 0 ? "primary" : "backup",
                 settings_backup_ssid()[0] ? " with backup configured" : "", settings_hostname());
    } else {
        ESP_LOGW(TAG, "no Wi-Fi configured, starting setup AP");
        start_ap();
    }
    return ESP_OK;
}

bool wifi_connected(void) { return s_connected; }
bool wifi_ap_active(void) { return s_ap_active; }
bool wifi_pairing(void) { return s_pairing; }

void wifi_current_ssid(char *buf, size_t n)
{
    if (!buf || !n)
        return;
    buf[0] = 0;
    if (!s_connected)
        return;
    wifi_ap_record_t rec;
    if (esp_wifi_sta_get_ap_info(&rec) == ESP_OK && rec.ssid[0]) {
        snprintf(buf, n, "%.32s", (const char *)rec.ssid);
    } else {
        snprintf(buf, n, "%s", s_cur_ssid);
    }
}

void wifi_mac(char *buf, size_t n)
{
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(buf, n, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

bool wifi_get_ip(char *buf, size_t n)
{
    esp_netif_ip_info_t ip;
    if (!s_connected || !s_sta_netif || esp_netif_get_ip_info(s_sta_netif, &ip) != ESP_OK) {
        if (n)
            buf[0] = 0;
        return false;
    }
    snprintf(buf, n, IPSTR, IP2STR(&ip.ip));
    return true;
}

int wifi_rssi(void)
{
    int rssi = 0;
    if (!s_connected || esp_wifi_sta_get_rssi(&rssi) != ESP_OK)
        return 0;
    return rssi;
}

void wifi_set_hostname(const char *hostname)
{
    if (s_sta_netif)
        esp_netif_set_hostname(s_sta_netif, hostname);
}

void wifi_ap_stop_after(int ms)
{
    if (s_ap_active)
        s_ap_stop_at = esp_timer_get_time() + (int64_t)ms * 1000LL;
}

int wifi_start_pairing(void)
{
    if (!settings_wifi_ssid()[0] && !settings_backup_ssid()[0])
        return -2;      // nothing configured: the setup AP is already the only mode
    if (!s_ap_active) {
        start_ap();
        if (!s_ap_active)
            return -1;
    }
    s_pairing = true;
    s_pairing_until = esp_timer_get_time() + PAIRING_TIMEOUT_US;
    ESP_LOGI(TAG, "pairing AP requested: open for 10 min on http://192.168.4.1/");
    return 0;
}

// ---- scan ---------------------------------------------------------------------
static size_t json_esc(char *dst, size_t cap, const char *s)
{
    size_t n = 0;
    for (; *s && n + 7 < cap; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            dst[n++] = '\\';
            dst[n++] = (char)c;
        } else if (c < 0x20) {
            dst[n++] = ' ';
        } else {
            dst[n++] = (char)c;
        }
    }
    if (cap)
        dst[n] = 0;
    return n;
}

int wifi_scan_json(char *buf, size_t cap)
{
    esp_wifi_scan_start(NULL, true);
    uint16_t num = 20;
    wifi_ap_record_t recs[20];
    memset(recs, 0, sizeof(recs));
    esp_wifi_scan_get_ap_records(&num, recs);
    // sort by RSSI (simple insertion, small N)
    for (int i = 1; i < num; i++) {
        wifi_ap_record_t t = recs[i];
        int j = i - 1;
        while (j >= 0 && recs[j].rssi < t.rssi) {
            recs[j + 1] = recs[j];
            j--;
        }
        recs[j + 1] = t;
    }
    size_t used = 0;
    int n = snprintf(buf, cap, "[");
    if (n < 0 || (size_t)n >= cap)
        return -1;
    used = (size_t)n;
    int first = 1;
    for (int i = 0; i < num && used + 128 < cap; i++) {
        if (recs[i].ssid[0] == 0)
            continue;
        char ssid[34];
        snprintf(ssid, sizeof(ssid), "%.32s", (const char *)recs[i].ssid);
        char esc[120];
        json_esc(esc, sizeof(esc), ssid);
        n = snprintf(buf + used, cap - used, "%s{\"ssid\":\"%s\",\"rssi\":%d,\"enc\":%d}",
                     first ? "" : ",", esc, recs[i].rssi, recs[i].authmode != WIFI_AUTH_OPEN);
        if (n < 0 || used + (size_t)n >= cap)
            break;
        used += (size_t)n;
        first = 0;
    }
    n = snprintf(buf + used, cap - used, "]");
    if (n < 0 || used + (size_t)n >= cap)
        return -1;
    return (int)(used + (size_t)n);
}

// ---- try credentials with rollback ---------------------------------------------
int wifi_set_credentials(const char *ssid, const char *pass, char *err, size_t errn)
{
    if (err && errn)
        err[0] = 0;
    if (!ssid || !ssid[0] || strlen(ssid) > 32 || strlen(pass) > 64) {
        if (err)
            snprintf(err, errn, "SSID 不能为空，且长度不能超过 32（密码不超过 64）");
        return -1;
    }
    // what the station runs now (the active candidate), to roll back to
    char old_ssid[33] = "", old_pass[65] = "";
    if (s_sta_enabled && s_cur_ssid[0]) {
        snprintf(old_ssid, sizeof(old_ssid), "%s", s_cur_ssid);
        candidate_get(s_cand, old_ssid, sizeof(old_ssid), old_pass, sizeof(old_pass));
    } else if (settings_wifi_ssid()[0]) {
        snprintf(old_ssid, sizeof(old_ssid), "%s", settings_wifi_ssid());
        snprintf(old_pass, sizeof(old_pass), "%s", settings_wifi_pass());
    }

    s_testing = true;
    xEventGroupClearBits(s_eg, BIT_GOT_IP);
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(150));
    wifi_config_t cfg;
    cfg_from(ssid, pass, &cfg);
    s_sta_enabled = true;
    esp_wifi_set_config(WIFI_IF_STA, &cfg);
    esp_wifi_connect();
    EventBits_t bits = xEventGroupWaitBits(s_eg, BIT_GOT_IP, pdTRUE, pdFALSE,
                                           pdMS_TO_TICKS(CONNECT_TIMEOUT_MS));
    if (bits & BIT_GOT_IP) {
        s_testing = false;
        if (!settings_set_wifi(ssid, pass)) {
            if (err)
                snprintf(err, errn, "已连接但保存配置失败");
            return -3;
        }
        s_cand = 0;
        snprintf(s_cur_ssid, sizeof(s_cur_ssid), "%s", ssid);
        s_trial_bad_until[0] = s_trial_bad_until[1] = 0;
        s_discon_since = 0;
        s_weak_ticks = 0;
        ESP_LOGI(TAG, "new Wi-Fi saved");
        return 0;
    }

    int reason = s_last_reason;
    ESP_LOGW(TAG, "trial of \"%s\" failed (reason %d), rolling back", ssid, reason);
    if (old_ssid[0]) {
        wifi_config_t oc;
        cfg_from(old_ssid, old_pass, &oc);
        xEventGroupClearBits(s_eg, BIT_GOT_IP);
        s_sta_enabled = true;
        esp_wifi_set_config(WIFI_IF_STA, &oc);
        snprintf(s_cur_ssid, sizeof(s_cur_ssid), "%s", old_ssid);
        esp_wifi_connect();
        xEventGroupWaitBits(s_eg, BIT_GOT_IP, pdTRUE, pdFALSE, pdMS_TO_TICKS(8000));
        s_discon_since = 0;
    } else {
        s_sta_enabled = false;     // stay in the setup AP
    }
    s_testing = false;
    if (err) {
        if (reason)
            snprintf(err, errn, "%s（原因码 %d），已恢复原配置", reason_text(reason), reason);
        else
            snprintf(err, errn, "连接超时，请确认是 2.4GHz Wi-Fi 且信号良好，已恢复原配置");
    }
    return -2;
}
