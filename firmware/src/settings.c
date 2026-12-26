#include "settings.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "local_config.h"

static const char *TAG = "settings";
#define NS "maint"
#define DEFAULT_SERVICE "EPSON L3151 (ESP32)"

static char s_ssid[33];
static char s_pass[65];
static char s_bssid[33];        // backup network
static char s_bpass[65];
static char s_service[48];
static char s_host[33];
static char s_pin[9];           // "" = no management PIN
static bool s_inited;

static const char *default_service(void)
{
#ifdef PRINTER_NAME
    return PRINTER_NAME[0] ? PRINTER_NAME : DEFAULT_SERVICE;
#else
    return DEFAULT_SERVICE;
#endif
}

static const char *default_host(void)
{
#ifdef HOSTNAME
    return HOSTNAME[0] ? HOSTNAME : "l3151-print";
#else
    return "l3151-print";
#endif
}

static void load_defaults(void)
{
#ifdef WIFI_SSID
    snprintf(s_ssid, sizeof(s_ssid), "%s", WIFI_SSID);
#else
    s_ssid[0] = 0;
#endif
#ifdef WIFI_PASSWORD
    snprintf(s_pass, sizeof(s_pass), "%s", WIFI_PASSWORD);
#else
    s_pass[0] = 0;
#endif
    s_bssid[0] = 0;
    s_bpass[0] = 0;
    s_pin[0] = 0;
    snprintf(s_service, sizeof(s_service), "%s", default_service());
    snprintf(s_host, sizeof(s_host), "%s", default_host());
}

static void read_str(nvs_handle_t h, const char *key, char *dst, size_t n, const char *def)
{
    size_t len = n;
    if (nvs_get_str(h, key, dst, &len) != ESP_OK)
        snprintf(dst, n, "%s", def);
}

void settings_init(void)
{
    if (s_inited)
        return;
    load_defaults();
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs init: %s (using .env defaults)", esp_err_to_name(err));
        s_inited = true;
        return;
    }
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        uint8_t have = 0;
        if (nvs_get_u8(h, "have", &have) == ESP_OK && have) {
            read_str(h, "ssid", s_ssid, sizeof(s_ssid), "");   // "" = stay in setup AP
            read_str(h, "pass", s_pass, sizeof(s_pass), "");
            read_str(h, "bssid", s_bssid, sizeof(s_bssid), "");
            read_str(h, "bpass", s_bpass, sizeof(s_bpass), "");
            read_str(h, "svc", s_service, sizeof(s_service), default_service());
            read_str(h, "host", s_host, sizeof(s_host), default_host());
            read_str(h, "pin", s_pin, sizeof(s_pin), "");
        }
        nvs_close(h);
    }
    s_inited = true;
    ESP_LOGI(TAG, "service \"%s\", host %s, wifi %s%s, pin %s", s_service, s_host,
             s_ssid[0] ? "configured" : "not configured", s_bssid[0] ? " + backup" : "",
             s_pin[0] ? "set" : "off");
}

const char *settings_wifi_ssid(void) { return s_ssid; }
const char *settings_wifi_pass(void) { return s_pass; }
const char *settings_backup_ssid(void) { return s_bssid; }
const char *settings_backup_pass(void) { return s_bpass; }
const char *settings_service_name(void) { return s_service; }
const char *settings_hostname(void) { return s_host; }
const char *settings_pin(void) { return s_pin; }

// ---------------------------------------------------------------------------
// NVS writes run on a short-lived task with an INTERNAL-RAM stack. Flash
// writes disable the cache; a pthread connection thread's stack lives in
// PSRAM and would trip assert(esp_ptr_in_dram(sp)) in
// spi_flash_disable_interrupts_caches_and_other_cpu.
// ---------------------------------------------------------------------------
typedef struct {
    int kind;                    // 0 = write every key, 1 = erase namespace
    char ssid[33], pass[65], bssid[33], bpass[65], svc[48], host[33], pin[9];
    bool ok;
    SemaphoreHandle_t done;
} nvs_job_t;

static void nvs_worker(void *arg)
{
    nvs_job_t *j = arg;
    nvs_handle_t h;
    j->ok = false;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        if (j->kind == 1) {
            j->ok = nvs_erase_all(h) == ESP_OK && nvs_commit(h) == ESP_OK;
        } else {
            uint8_t have = 1;
            j->ok = nvs_set_u8(h, "have", have) == ESP_OK
                    && nvs_set_str(h, "ssid", j->ssid) == ESP_OK
                    && nvs_set_str(h, "pass", j->pass) == ESP_OK
                    && nvs_set_str(h, "bssid", j->bssid) == ESP_OK
                    && nvs_set_str(h, "bpass", j->bpass) == ESP_OK
                    && nvs_set_str(h, "svc", j->svc) == ESP_OK
                    && nvs_set_str(h, "host", j->host) == ESP_OK
                    && nvs_set_str(h, "pin", j->pin) == ESP_OK
                    && nvs_commit(h) == ESP_OK;
        }
        nvs_close(h);
    }
    xSemaphoreGive(j->done);
    vTaskDelete(NULL);
}

static bool nvs_run(nvs_job_t *j)
{
    j->done = xSemaphoreCreateBinary();
    j->ok = false;
    if (!j->done)
        return false;
    if (xTaskCreate(nvs_worker, "nvs_wr", 4096, j, 5, NULL) != pdPASS) {
        vSemaphoreDelete(j->done);
        return false;
    }
    xSemaphoreTake(j->done, portMAX_DELAY);
    vSemaphoreDelete(j->done);
    return j->ok;
}

// Writes the current RAM values to NVS (the setters update RAM, persist, and
// put the old values back when the write fails).
static bool persist(void)
{
    nvs_job_t j;
    memset(&j, 0, sizeof(j));
    j.kind = 0;
    snprintf(j.ssid, sizeof(j.ssid), "%s", s_ssid);
    snprintf(j.pass, sizeof(j.pass), "%s", s_pass);
    snprintf(j.bssid, sizeof(j.bssid), "%s", s_bssid);
    snprintf(j.bpass, sizeof(j.bpass), "%s", s_bpass);
    snprintf(j.svc, sizeof(j.svc), "%s", s_service);
    snprintf(j.host, sizeof(j.host), "%s", s_host);
    snprintf(j.pin, sizeof(j.pin), "%s", s_pin);
    return nvs_run(&j);
}

bool settings_set_wifi(const char *ssid, const char *pass)
{
    if (strlen(ssid) > 32 || strlen(pass) > 64)
        return false;
    char o_ssid[33], o_pass[65];
    snprintf(o_ssid, sizeof(o_ssid), "%s", s_ssid);
    snprintf(o_pass, sizeof(o_pass), "%s", s_pass);
    snprintf(s_ssid, sizeof(s_ssid), "%s", ssid);
    snprintf(s_pass, sizeof(s_pass), "%s", pass);
    if (!persist()) {
        snprintf(s_ssid, sizeof(s_ssid), "%s", o_ssid);
        snprintf(s_pass, sizeof(s_pass), "%s", o_pass);
        ESP_LOGE(TAG, "saving Wi-Fi failed");
        return false;
    }
    return true;
}

bool settings_set_wifi_backup(const char *ssid, const char *pass)
{
    if (strlen(ssid) > 32 || strlen(pass) > 64)
        return false;
    char o_ssid[33], o_pass[65];
    snprintf(o_ssid, sizeof(o_ssid), "%s", s_bssid);
    snprintf(o_pass, sizeof(o_pass), "%s", s_bpass);
    snprintf(s_bssid, sizeof(s_bssid), "%s", ssid);
    snprintf(s_bpass, sizeof(s_bpass), "%s", pass);
    if (!persist()) {
        snprintf(s_bssid, sizeof(s_bssid), "%s", o_ssid);
        snprintf(s_bpass, sizeof(s_bpass), "%s", o_pass);
        ESP_LOGE(TAG, "saving backup Wi-Fi failed");
        return false;
    }
    return true;
}

bool settings_valid_hostname(const char *h)
{
    size_t n = strlen(h);
    if (n < 1 || n > 32 || h[0] == '-' || h[n - 1] == '-')
        return false;
    for (size_t i = 0; i < n; i++) {
        char c = h[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
            return false;
    }
    return true;
}

bool settings_valid_service_name(const char *s)
{
    size_t n = strlen(s);
    if (n < 1 || n > 40 || s[0] == ' ')
        return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f)
            return false;
    }
    return true;
}

bool settings_valid_pin(const char *pin)
{
    size_t n = strlen(pin);
    if (n < 4 || n > 8)
        return false;
    for (size_t i = 0; i < n; i++)
        if (pin[i] < '0' || pin[i] > '9')
            return false;
    return true;
}

int settings_set_names(const char *service, const char *host)
{
    if (!settings_valid_service_name(service))
        return -2;
    if (!settings_valid_hostname(host))
        return -1;
    char o_svc[48], o_host[33];
    snprintf(o_svc, sizeof(o_svc), "%s", s_service);
    snprintf(o_host, sizeof(o_host), "%s", s_host);
    snprintf(s_service, sizeof(s_service), "%s", service);
    snprintf(s_host, sizeof(s_host), "%s", host);
    if (!persist()) {
        snprintf(s_service, sizeof(s_service), "%s", o_svc);
        snprintf(s_host, sizeof(s_host), "%s", o_host);
        return -3;
    }
    return 0;
}

bool settings_reset_names(void)
{
    char o_svc[48], o_host[33];
    snprintf(o_svc, sizeof(o_svc), "%s", s_service);
    snprintf(o_host, sizeof(o_host), "%s", s_host);
    snprintf(s_service, sizeof(s_service), "%s", default_service());
    snprintf(s_host, sizeof(s_host), "%s", default_host());
    if (!persist()) {
        snprintf(s_service, sizeof(s_service), "%s", o_svc);
        snprintf(s_host, sizeof(s_host), "%s", o_host);
        return false;
    }
    return true;
}

bool settings_set_pin(const char *pin)
{
    if (pin[0] && !settings_valid_pin(pin))
        return false;
    char o_pin[9];
    snprintf(o_pin, sizeof(o_pin), "%s", s_pin);
    snprintf(s_pin, sizeof(s_pin), "%s", pin);
    if (!persist()) {
        snprintf(s_pin, sizeof(s_pin), "%s", o_pin);
        return false;
    }
    ESP_LOGI(TAG, "management PIN %s", s_pin[0] ? "changed" : "cleared");
    return true;
}

void settings_clear_all(void)
{
    nvs_job_t j;
    memset(&j, 0, sizeof(j));
    j.kind = 1;
    if (!nvs_run(&j))
        ESP_LOGW(TAG, "NVS erase failed");
    load_defaults();
    s_inited = true;
}
