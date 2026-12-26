#include "maint.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "driver/temperature_sensor.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "airprint_esp.h"
#include "debug.h"
#include "history.h"
#include "maint_page.h"
#include "print_job.h"
#include "settings.h"
#include "usb_printer.h"
#include "wifi.h"

static const char *TAG = "maint";

// ---------------------------------------------------------------------------
// on-chip temperature sensor (ESP32-S3 die temperature, not ambient)
// ---------------------------------------------------------------------------
static temperature_sensor_handle_t s_tsens;
static SemaphoreHandle_t s_tsens_lock;

void maint_init(void)
{
    temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    esp_err_t err = temperature_sensor_install(&cfg, &s_tsens);
    if (err == ESP_OK)
        err = temperature_sensor_enable(s_tsens);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "temperature sensor unavailable: %s", esp_err_to_name(err));
        s_tsens = NULL;
        return;
    }
    s_tsens_lock = xSemaphoreCreateMutex();
    float c = 0;
    if (temperature_sensor_get_celsius(s_tsens, &c) == ESP_OK)
        ESP_LOGI(TAG, "chip temperature sensor ready: %.1f C", c);
}

static bool read_chip_temp(float *out)
{
    if (!s_tsens)
        return false;
    if (s_tsens_lock)
        xSemaphoreTake(s_tsens_lock, portMAX_DELAY);
    esp_err_t err = temperature_sensor_get_celsius(s_tsens, out);
    if (s_tsens_lock)
        xSemaphoreGive(s_tsens_lock);
    return err == ESP_OK;
}

// ---------------------------------------------------------------------------
// tiny JSON builder
// ---------------------------------------------------------------------------
typedef struct {
    char *p;
    size_t len, cap;
} jb_t;

static void jb_addf(jb_t *b, const char *fmt, ...)
{
    if (b->len + 1 >= b->cap)
        return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b->p + b->len, b->cap - b->len, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n >= b->cap - b->len)
        b->len = b->cap - 1;
    else
        b->len += (size_t)n;
}

static void jb_str(jb_t *b, const char *s)
{
    jb_addf(b, "\"");
    char tmp[4];
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            tmp[0] = '\\';
            tmp[1] = (char)c;
            tmp[2] = 0;
            jb_addf(b, "%s", tmp);
        } else if (c == '\n') {
            jb_addf(b, "\\n");
        } else if (c == '\r') {
            jb_addf(b, "\\r");
        } else if (c == '\t') {
            jb_addf(b, "\\t");
        } else if (c < 0x20) {
            jb_addf(b, " ");
        } else {
            tmp[0] = (char)c;
            tmp[1] = 0;
            jb_addf(b, "%s", tmp);
        }
    }
    jb_addf(b, "\"");
}

static void send_json(airprint_http_t *h, const char *status, char *buf, size_t len)
{
    airprint_http_send_ex(h, status, "application/json; charset=utf-8", "Cache-Control: no-store\r\n", buf, len);
}

static void send_err(airprint_http_t *h, const char *status, const char *msg)
{
    char buf[320];
    jb_t b = {buf, 0, sizeof(buf)};
    jb_addf(&b, "{\"ok\":false,\"error\":");
    jb_str(&b, msg);
    jb_addf(&b, "}");
    send_json(h, status, buf, b.len);
}

// ---------------------------------------------------------------------------
// request body (form-urlencoded) helpers
// ---------------------------------------------------------------------------
static int read_body(airprint_http_t *h, char *buf, size_t cap)
{
    size_t total = 0;
    while (total + 1 < cap) {
        int n = airprint_http_read_body(h, buf + total, cap - 1 - total);
        if (n < 0)
            return -1;
        if (n == 0)
            break;
        total += (size_t)n;
    }
    buf[total] = 0;
    return (int)total;
}

static void url_decode(const char *src, size_t n, char *dst, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < cap; i++) {
        char c = src[i];
        if (c == '+') {
            dst[o++] = ' ';
        } else if (c == '%' && i + 2 < n) {
            int hi = src[i + 1], lo = src[i + 2];
            int h = hi >= '0' && hi <= '9' ? hi - '0' : hi >= 'a' && hi <= 'f' ? hi - 'a' + 10 : hi >= 'A' && hi <= 'F' ? hi - 'A' + 10 : -1;
            int l = lo >= '0' && lo <= '9' ? lo - '0' : lo >= 'a' && lo <= 'f' ? lo - 'a' + 10 : lo >= 'A' && lo <= 'F' ? lo - 'A' + 10 : -1;
            if (h >= 0 && l >= 0) {
                dst[o++] = (char)((h << 4) | l);
                i += 2;
            } else {
                dst[o++] = c;
            }
        } else {
            dst[o++] = c;
        }
    }
    dst[o] = 0;
}

static bool form_get(const char *body, const char *key, char *out, size_t cap)
{
    size_t klen = strlen(key);
    const char *p = body;
    while (p && *p) {
        const char *amp = strchr(p, '&');
        size_t plen = amp ? (size_t)(amp - p) : strlen(p);
        if (plen >= klen + 1 && !strncmp(p, key, klen) && p[klen] == '=') {
            url_decode(p + klen + 1, plen - klen - 1, out, cap);
            return true;
        }
        p = amp ? amp + 1 : NULL;
    }
    if (cap)
        out[0] = 0;
    return false;
}

// ---------------------------------------------------------------------------
// local jobs: the web test page is not an IPP job, so it gets its own little
// ring (the recent-jobs list merges it, the cancel button covers it too)
// ---------------------------------------------------------------------------
#define LOCAL_JOBS 4
typedef struct {
    bool used, running;
    char state[12];
    int64_t ended_us;        // esp_timer time; 0 while running
} local_job_t;
static local_job_t s_local[LOCAL_JOBS];
static int s_local_next;
static volatile bool s_local_cancel;
static portMUX_TYPE s_local_mux = portMUX_INITIALIZER_UNLOCKED;

static void local_job_start(void)
{
    taskENTER_CRITICAL(&s_local_mux);
    s_local_next = (s_local_next + 1) % LOCAL_JOBS;
    local_job_t *l = &s_local[s_local_next];
    l->used = true;
    l->running = true;
    l->ended_us = 0;
    snprintf(l->state, sizeof(l->state), "processing");
    s_local_cancel = false;
    taskEXIT_CRITICAL(&s_local_mux);
}

static void local_job_end(bool ok, bool canceled)
{
    taskENTER_CRITICAL(&s_local_mux);
    local_job_t *l = &s_local[s_local_next];
    if (l->used) {
        l->running = false;
        l->ended_us = esp_timer_get_time();
        snprintf(l->state, sizeof(l->state), "%s", ok ? "completed" : canceled ? "canceled" : "failed");
    }
    taskEXIT_CRITICAL(&s_local_mux);
}

static const char *reset_reason_str(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "上电";
    case ESP_RST_EXT: return "外部复位";
    case ESP_RST_SW: return "软件重启";
    case ESP_RST_PANIC: return "异常崩溃";
    case ESP_RST_INT_WDT: return "中断看门狗";
    case ESP_RST_TASK_WDT: return "任务看门狗";
    case ESP_RST_WDT: return "看门狗";
    case ESP_RST_BROWNOUT: return "欠压掉电";
    case ESP_RST_DEEPSLEEP: return "深睡唤醒";
    default: return "未知";
    }
}

// ---------------------------------------------------------------------------
// GET /api/status
// ---------------------------------------------------------------------------
static void handle_status(airprint_http_t *h)
{
    char *buf = malloc(2560);
    if (!buf) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {buf, 0, 2560};
    airprint_activity_t a;
    memset(&a, 0, sizeof(a));
    airprint_get_activity(0, &a);
    const printer_driver_t *drv = print_job_driver(0);
    bool present = usb_printer_connected(0);
    bool supported = print_job_unknown_printer(0)[0] == 0;
    char ip[20] = "";
    wifi_get_ip(ip, sizeof(ip));
    char cur_ssid[36] = "";
    wifi_current_ssid(cur_ssid, sizeof(cur_ssid));
    char mac[20] = "";
    wifi_mac(mac, sizeof(mac));
    usb_printer_info_t info;
    memset(&info, 0, sizeof(info));
    bool have_info = usb_printer_get_info(0, &info);
    bool busy = usb_printer_job_active(0);
    const esp_app_desc_t *app = esp_app_get_description();
    time_t now = time(NULL);
    bool tsync = now > 1700000000;

    jb_addf(&b, "{\"wifi\":{\"connected\":%s,\"ap\":%s,\"pairing\":%s,\"ssid\":", wifi_connected() ? "true" : "false",
            wifi_ap_active() ? "true" : "false", wifi_pairing() ? "true" : "false");
    jb_str(&b, cur_ssid);
    jb_addf(&b, ",\"cfg_ssid\":");
    jb_str(&b, settings_wifi_ssid());
    jb_addf(&b, ",\"backup_ssid\":");
    jb_str(&b, settings_backup_ssid());
    jb_addf(&b, ",\"ip\":\"%s\",\"rssi\":%d,\"mac\":\"%s\",\"ap_ssid\":", ip, wifi_rssi(), mac);
    jb_str(&b, SETTINGS_AP_SSID);

    jb_addf(&b, "},\"printer\":{\"present\":%s,\"supported\":%s,\"connected\":%s,\"state\":%d,\"busy\":%s,\"message\":",
            present ? "true" : "false", supported ? "true" : "false", a.status.connected ? "true" : "false", a.state,
            busy ? "true" : "false");
    jb_str(&b, a.status.message);
    jb_addf(&b, ",\"model\":");
    jb_str(&b, drv ? drv->make_model : "");
    jb_addf(&b, ",\"driver\":");
    jb_str(&b, drv ? drv->id : "");
    jb_addf(&b, ",\"vid\":%u,\"pid\":%u", have_info ? (unsigned)info.vid : 0, have_info ? (unsigned)info.pid : 0);
    jb_addf(&b, ",\"name\":");
    jb_str(&b, settings_service_name());
    jb_addf(&b, ",\"device\":");
    jb_str(&b, a.status.device);
    if (a.job.id) {
        jb_addf(&b, ",\"job\":{\"name\":");
        jb_str(&b, a.job.name);
        jb_addf(&b, ",\"state\":");
        jb_str(&b, a.job.state ? a.job.state : "");
        jb_addf(&b, ",\"percent\":%d}", a.job.percent);
    } else {
        jb_addf(&b, ",\"job\":null");
    }

    jb_addf(&b, "},\"system\":{\"version\":");
    jb_str(&b, app->version);
    char built[40];
    snprintf(built, sizeof(built), "%s %s", app->date, app->time);
    jb_addf(&b, ",\"built\":");
    jb_str(&b, built);
    jb_addf(&b, ",\"uptime\":%lu,\"heap\":%u,\"psram\":%u,\"hostname\":",
            (unsigned long)(esp_timer_get_time() / 1000000),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    jb_str(&b, settings_hostname());
    jb_addf(&b, ",\"service\":");
    jb_str(&b, settings_service_name());
    jb_addf(&b, ",\"reset\":");
    jb_str(&b, reset_reason_str());
    float chip_temp = 0;
    bool has_temp = read_chip_temp(&chip_temp);

    jb_addf(&b, ",\"epoch\":%ld,\"time_synced\":%s,\"pin_set\":%s,\"mdns\":%s", (long)(tsync ? now : 0),
            tsync ? "true" : "false", settings_pin()[0] ? "true" : "false",
            airprint_esp_mdns_ok() ? "true" : "false");
    if (has_temp)
        jb_addf(&b, ",\"temp\":%.1f}}", (double)chip_temp);
    else
        jb_addf(&b, ",\"temp\":null}}");

    send_json(h, "200 OK", buf, b.len);
    free(buf);
}

// ---------------------------------------------------------------------------
// POST /api/wifi  (ssid, pass)
// ---------------------------------------------------------------------------
typedef struct {
    char ssid[40];
    char pass[80];
} cred_arg_t;

static void wifi_change_task(void *arg)
{
    cred_arg_t *a = arg;
    // let the HTTP response leave before the station switches network
    vTaskDelay(pdMS_TO_TICKS(800));
    char err[200];
    int rc = wifi_set_credentials(a->ssid, a->pass, err, sizeof(err));
    if (rc)
        ESP_LOGW(TAG, "Wi-Fi change failed: %s", err);
    else
        ESP_LOGI(TAG, "Wi-Fi changed by web UI");
    free(a);
    vTaskDelete(NULL);
}

static void handle_wifi_post(airprint_http_t *h)
{
    char body[600];
    if (read_body(h, body, sizeof(body)) < 0) {
        send_err(h, "400 Bad Request", "bad body");
        return;
    }
    char ssid[40], pass[80];
    form_get(body, "ssid", ssid, sizeof(ssid));
    form_get(body, "pass", pass, sizeof(pass));
    if (!ssid[0]) {
        send_err(h, "400 Bad Request", "SSID 不能为空");
        return;
    }
    char *buf = malloc(512);
    if (!buf) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {buf, 0, 512};
    if (wifi_ap_active()) {
        // provisioning: the browser is on the setup AP, which stays up while
        // the station tries; answer synchronously, then close it shortly.
        char err[200];
        int rc = wifi_set_credentials(ssid, pass, err, sizeof(err));
        if (rc == 0) {
            char ip[20] = "";
            wifi_get_ip(ip, sizeof(ip));
            jb_addf(&b, "{\"ok\":true,\"ip\":\"%s\",\"hostname\":", ip);
            jb_str(&b, settings_hostname());
            jb_addf(&b, "}");
            send_json(h, "200 OK", buf, b.len);
            wifi_ap_stop_after(3000);
        } else {
            b.len = 0;
            jb_addf(&b, "{\"ok\":false,\"error\":");
            jb_str(&b, err);
            jb_addf(&b, "}");
            send_json(h, "200 OK", buf, b.len);
        }
    } else if (wifi_connected()) {
        // station change: answer at once, then try in the background (the
        // connection to the old network drops; on failure the old one returns)
        cred_arg_t *a = calloc(1, sizeof(*a));
        if (!a) {
            free(buf);
            send_err(h, "500 Internal Server Error", "out of memory");
            return;
        }
        snprintf(a->ssid, sizeof(a->ssid), "%s", ssid);
        snprintf(a->pass, sizeof(a->pass), "%s", pass);
        if (xTaskCreate(wifi_change_task, "wifi_change", 4096, a, 4, NULL) != pdPASS) {
            free(a);
            free(buf);
            send_err(h, "500 Internal Server Error", "no task");
            return;
        }
        jb_addf(&b, "{\"ok\":true,\"pending\":true}");
        send_json(h, "200 OK", buf, b.len);
    } else {
        b.len = 0;
        jb_addf(&b, "{\"ok\":false,\"error\":\"当前未联网也不在配网模式，请稍候再试\"}");
        send_json(h, "200 OK", buf, b.len);
    }
    free(buf);
}

// ---------------------------------------------------------------------------
// POST /api/settings (service, host)
// ---------------------------------------------------------------------------
static void handle_settings_post(airprint_http_t *h)
{
    char body[400];
    if (read_body(h, body, sizeof(body)) < 0) {
        send_err(h, "400 Bad Request", "bad body");
        return;
    }
    char svc[80], host[64];
    form_get(body, "service", svc, sizeof(svc));
    form_get(body, "host", host, sizeof(host));
    int rc = settings_set_names(svc, host);
    char *buf = malloc(400);
    if (!buf) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {buf, 0, 400};
    if (rc == 0) {
        airprint_esp_names_changed(settings_hostname());
        wifi_set_hostname(settings_hostname());
        jb_addf(&b, "{\"ok\":true,\"service\":");
        jb_str(&b, settings_service_name());
        jb_addf(&b, ",\"hostname\":");
        jb_str(&b, settings_hostname());
        jb_addf(&b, "}");
        ESP_LOGI(TAG, "renamed: service \"%s\", host %s", settings_service_name(), settings_hostname());
    } else {
        const char *msg = rc == -1 ? "主机名只能是小写字母、数字和连字符（1–32 位，首尾不能是连字符）"
                          : rc == -2 ? "服务名称不能为空（最多 40 字节）"
                                     : "保存到 NVS 失败";
        jb_addf(&b, "{\"ok\":false,\"error\":");
        jb_str(&b, msg);
        jb_addf(&b, "}");
    }
    send_json(h, "200 OK", buf, b.len);
    free(buf);
}

// ---------------------------------------------------------------------------
// POST /api/printer/testpage
// ---------------------------------------------------------------------------
static void handle_testpage(airprint_http_t *h)
{
    char *buf = malloc(400);
    if (!buf) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {buf, 0, 400};
    if (usb_printer_job_active(0)) {
        jb_addf(&b, "{\"ok\":false,\"error\":\"打印机正忙（正在打印或测试）\"}");
    } else if (print_job_unknown_printer(0)[0]) {
        jb_addf(&b, "{\"ok\":false,\"error\":\"未识别的打印机\"}");
    } else {
        print_stats_t st;
        memset(&st, 0, sizeof(st));
        int dpi = print_job_default_dpi(0);
        local_job_start();
        esp_err_t err = print_job_test_page(0, false, dpi, &st);
        bool canceled = s_local_cancel && err != ESP_OK;
        local_job_end(err == ESP_OK, canceled);
        history_add(HIST_SRC_WEB_TEST, err == ESP_OK ? HIST_DONE : canceled ? HIST_CANCELED : HIST_FAILED, "",
                    err == ESP_OK ? 1 : 0, st.bytes, st.ms);
        if (err == ESP_OK) {
            jb_addf(&b, "{\"ok\":true,\"bytes\":%u,\"ms\":%u,\"dpi\":%d}", (unsigned)st.bytes, (unsigned)st.ms, dpi);
        } else {
            jb_addf(&b, "{\"ok\":false,\"error\":\"打印失败：%s%s\"}", esp_err_to_name(err),
                    s_local_cancel ? "（已取消）" : "");
        }
    }
    send_json(h, "200 OK", buf, b.len);
    free(buf);
}

// ---------------------------------------------------------------------------
// GET /api/log  (last ~12 KB of the RAM log ring, JSON-escaped)
// ---------------------------------------------------------------------------
static void handle_log(airprint_http_t *h)
{
    const size_t want = 12 * 1024 + 1;     // +1 for the terminator
    char *tail = heap_caps_malloc(want, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tail)
        tail = malloc(want);
    if (!tail) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    size_t n = debug_log_tail(tail, want - 1);
    tail[n] = 0;
    size_t cap = n * 2 + 64;               // every byte may escape to 2 chars
    char *out = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out)
        out = malloc(cap);
    if (!out) {
        free(tail);
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {out, 0, cap};
    jb_addf(&b, "{\"ok\":true,\"bytes\":%u,\"text\":", (unsigned)n);
    jb_str(&b, tail);
    jb_addf(&b, "}");
    send_json(h, "200 OK", out, b.len);
    free(out);
    free(tail);
}

// ---------------------------------------------------------------------------
// GET /api/history?limit=10&offset=0  (persistent print history, newest first)
// ---------------------------------------------------------------------------
static int query_int(const char *path, const char *key, int def)
{
    const char *q = strchr(path, '?');
    if (!q)
        return def;
    size_t klen = strlen(key);
    const char *p = q + 1;
    while (p && *p) {
        if (!strncmp(p, key, klen) && p[klen] == '=') {
            int v = atoi(p + klen + 1);
            return v < 0 ? def : v;
        }
        p = strchr(p, '&');
        if (p)
            p++;
    }
    return def;
}

static const char *hist_src_name(uint8_t s)
{
    switch (s) {
    case HIST_SRC_AIRPRINT: return "airprint";
    case HIST_SRC_WEB_TEST: return "web";
    case HIST_SRC_BTN_TEST: return "btn";
    default: return "other";
    }
}

static const char *hist_state_name(uint8_t s)
{
    switch (s) {
    case HIST_DONE: return "completed";
    case HIST_CANCELED: return "canceled";
    default: return "failed";
    }
}

static void handle_history(airprint_http_t *h, const char *fullpath)
{
    int limit = query_int(fullpath, "limit", 10);
    int offset = query_int(fullpath, "offset", 0);
    if (limit < 1)
        limit = 10;
    if (limit > 20)
        limit = 20;
    hist_rec_t recs[20];
    int total = 0;
    int n = history_list(recs, limit, offset, &total);
    const size_t cap = 4096;
    char *buf = malloc(cap);
    if (!buf) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {buf, 0, cap};
    jb_addf(&b, "{\"ok\":true,\"total\":%d,\"items\":[", total);
    for (int i = 0; i < n; i++) {
        const hist_rec_t *r = &recs[i];
        jb_addf(&b,
                "%s{\"id\":%lu,\"ts\":%lu,\"up\":%lu,\"dur_ms\":%lu,\"bytes\":%lu,\"pages\":%u,\"source\":\"%s\","
                "\"state\":\"%s\",\"name\":",
                i ? "," : "", (unsigned long)r->id, (unsigned long)r->ts, (unsigned long)r->up,
                (unsigned long)r->dur_ms, (unsigned long)r->bytes, (unsigned)r->pages, hist_src_name(r->source),
                hist_state_name(r->state));
        jb_str(&b, r->name);
        jb_addf(&b, "}");
    }
    jb_addf(&b, "]}");
    send_json(h, "200 OK", buf, b.len);
    free(buf);
}

// ---------------------------------------------------------------------------
// GET /api/jobs  (recent jobs: IPP jobs + local test pages, newest first)
// ---------------------------------------------------------------------------
typedef struct {
    int id;
    bool local;
    char name[64];
    char state[16];
    int pages;
    long ago;               // seconds since it ended, -1 while running
} job_row_t;

static void handle_jobs(airprint_http_t *h)
{
    job_row_t rows[16];
    int nr = 0;
    airprint_job_info_t jobs[10];
    int n = airprint_get_jobs(0, jobs, 10);
    for (int i = 0; i < n && nr < 16; i++) {
        job_row_t *r = &rows[nr++];
        memset(r, 0, sizeof(*r));
        r->id = jobs[i].id;
        r->local = false;
        snprintf(r->name, sizeof(r->name), "%s", jobs[i].name);
        snprintf(r->state, sizeof(r->state), "%s", jobs[i].state ? jobs[i].state : "");
        r->pages = jobs[i].pages;
        r->ago = jobs[i].ended_ago;
    }
    local_job_t loc[LOCAL_JOBS];
    taskENTER_CRITICAL(&s_local_mux);
    memcpy(loc, s_local, sizeof(loc));
    taskEXIT_CRITICAL(&s_local_mux);
    int64_t now_us = esp_timer_get_time();
    for (int i = 0; i < LOCAL_JOBS && nr < 16; i++) {
        if (!loc[i].used)
            continue;
        job_row_t *r = &rows[nr++];
        memset(r, 0, sizeof(*r));
        r->local = true;
        snprintf(r->name, sizeof(r->name), "%s", "网页测试页");
        snprintf(r->state, sizeof(r->state), "%s", loc[i].state);
        r->pages = !strcmp(loc[i].state, "completed") ? 1 : 0;
        r->ago = loc[i].running ? -1 : (long)((now_us - loc[i].ended_us) / 1000000);
    }
    // running first, then most recently finished
    for (int i = 1; i < nr; i++) {
        job_row_t t = rows[i];
        long kt = t.ago < 0 ? -1 : t.ago;
        int j = i - 1;
        while (j >= 0) {
            long kj = rows[j].ago < 0 ? -1 : rows[j].ago;
            if (kj <= kt)
                break;
            rows[j + 1] = rows[j];
            j--;
        }
        rows[j + 1] = t;
    }

    const size_t cap = 3072;
    char *buf = malloc(cap);
    if (!buf) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {buf, 0, cap};
    jb_addf(&b, "{\"ok\":true,\"jobs\":[");
    for (int i = 0; i < nr && i < 10; i++) {
        const job_row_t *r = &rows[i];
        jb_addf(&b, "%s{\"id\":%d,\"local\":%s,\"name\":", i ? "," : "", r->id, r->local ? "true" : "false");
        jb_str(&b, r->name);
        jb_addf(&b, ",\"state\":");
        jb_str(&b, r->state);
        jb_addf(&b, ",\"pages\":%d,\"ended_ago\":%ld}", r->pages, r->ago);
    }
    jb_addf(&b, "]}");
    send_json(h, "200 OK", buf, b.len);
    free(buf);
}

// ---------------------------------------------------------------------------
// POST /api/printer/cancel  (cancel the job in progress: IPP or local test page)
// ---------------------------------------------------------------------------
static void handle_cancel(airprint_http_t *h)
{
    char *buf = malloc(256);
    if (!buf) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {buf, 0, 256};
    if (airprint_cancel_active(0) == 0) {
        jb_addf(&b, "{\"ok\":true}");
        ESP_LOGI(TAG, "cancel requested by web UI");
    } else if (usb_printer_job_active(0)) {
        s_local_cancel = true;
        usb_printer_cancel(0);
        jb_addf(&b, "{\"ok\":true}");
        ESP_LOGI(TAG, "local test page cancel requested by web UI");
    } else {
        jb_addf(&b, "{\"ok\":false,\"error\":\"当前没有正在进行的作业\"}");
    }
    send_json(h, "200 OK", buf, b.len);
    free(buf);
}

// ---------------------------------------------------------------------------
// POST /api/printer/recheck  (USB port status + device info, fresh read)
// ---------------------------------------------------------------------------
static void handle_recheck(airprint_http_t *h)
{
    char *buf = malloc(512);
    if (!buf) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {buf, 0, 512};
    if (usb_printer_job_active(0)) {
        jb_addf(&b, "{\"ok\":false,\"error\":\"打印机正忙，请等打印结束后再检测\"}");
    } else {
        usb_printer_info_t info;
        memset(&info, 0, sizeof(info));
        bool conn = usb_printer_get_info(0, &info);
        uint8_t st = 0;
        esp_err_t perr = conn ? usb_printer_port_status(0, &st) : ESP_FAIL;
        jb_addf(&b, "{\"ok\":true,\"connected\":%s", conn ? "true" : "false");
        if (conn) {
            jb_addf(&b, ",\"vid\":%u,\"pid\":%u,\"supported\":%s,\"product\":", (unsigned)info.vid,
                    (unsigned)info.pid, info.supported ? "true" : "false");
            jb_str(&b, info.product);
            if (perr == ESP_OK)
                jb_addf(&b, ",\"port_status\":%u,\"paper_empty\":%s,\"selected\":%s,\"no_error\":%s}", (unsigned)st,
                        (st & 0x20) ? "true" : "false", (st & 0x10) ? "true" : "false",
                        (st & 0x08) ? "true" : "false");
            else
                jb_addf(&b, ",\"port_status\":-1}");
        } else {
            jb_addf(&b, "}");
        }
    }
    send_json(h, "200 OK", buf, b.len);
    free(buf);
}

// ---------------------------------------------------------------------------
// POST /api/settings/defaults  (back to the compiled-in service name / host)
// ---------------------------------------------------------------------------
static void handle_defaults(airprint_http_t *h)
{
    char *buf = malloc(400);
    if (!buf) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {buf, 0, 400};
    if (!settings_reset_names()) {
        jb_addf(&b, "{\"ok\":false,\"error\":\"保存到 NVS 失败\"}");
    } else {
        airprint_esp_names_changed(settings_hostname());
        wifi_set_hostname(settings_hostname());
        ESP_LOGI(TAG, "names reset: service \"%s\", host %s", settings_service_name(), settings_hostname());
        jb_addf(&b, "{\"ok\":true,\"service\":");
        jb_str(&b, settings_service_name());
        jb_addf(&b, ",\"hostname\":");
        jb_str(&b, settings_hostname());
        jb_addf(&b, "}");
    }
    send_json(h, "200 OK", buf, b.len);
    free(buf);
}

// ---------------------------------------------------------------------------
// POST /api/wifi/pairing  (open the setup AP on demand, 10 min, station stays)
// ---------------------------------------------------------------------------
static void handle_pairing(airprint_http_t *h)
{
    char *buf = malloc(320);
    if (!buf) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {buf, 0, 320};
    int rc = wifi_start_pairing();
    if (rc == 0) {
        ESP_LOGI(TAG, "pairing AP started by web UI");
        jb_addf(&b, "{\"ok\":true,\"ssid\":\"" SETTINGS_AP_SSID "\",\"ip\":\"192.168.4.1\",\"seconds\":600}");
    } else if (rc == -2) {
        jb_addf(&b, "{\"ok\":false,\"error\":\"尚未配置任何 Wi-Fi，设备已处于配网模式\"}");
    } else {
        jb_addf(&b, "{\"ok\":false,\"error\":\"无法开启配网热点\"}");
    }
    send_json(h, "200 OK", buf, b.len);
    free(buf);
}

// ---------------------------------------------------------------------------
// POST /api/wifi/backup  (ssid, pass; empty ssid clears the backup network)
// ---------------------------------------------------------------------------
static void handle_backup(airprint_http_t *h)
{
    char body[400];
    if (read_body(h, body, sizeof(body)) < 0) {
        send_err(h, "400 Bad Request", "bad body");
        return;
    }
    char ssid[40], pass[80];
    form_get(body, "ssid", ssid, sizeof(ssid));
    form_get(body, "pass", pass, sizeof(pass));
    char *buf = malloc(320);
    if (!buf) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {buf, 0, 320};
    if (strlen(ssid) > 32 || strlen(pass) > 64) {
        jb_addf(&b, "{\"ok\":false,\"error\":\"SSID 最长 32 字节，密码最长 64 字节\"}");
    } else if (!settings_set_wifi_backup(ssid, pass)) {
        jb_addf(&b, "{\"ok\":false,\"error\":\"保存到 NVS 失败\"}");
    } else {
        ESP_LOGI(TAG, "backup Wi-Fi %s", ssid[0] ? "saved" : "cleared");
        jb_addf(&b, "{\"ok\":true,\"backup_ssid\":");
        jb_str(&b, settings_backup_ssid());
        jb_addf(&b, "}");
    }
    send_json(h, "200 OK", buf, b.len);
    free(buf);
}

// ---------------------------------------------------------------------------
// POST /api/pin  (old, new; new "" removes the PIN). Exempt from the PIN check.
// ---------------------------------------------------------------------------
static void handle_pin(airprint_http_t *h)
{
    char body[200];
    if (read_body(h, body, sizeof(body)) < 0) {
        send_err(h, "400 Bad Request", "bad body");
        return;
    }
    char old[16] = "", nw[16] = "";
    form_get(body, "old", old, sizeof(old));
    form_get(body, "new", nw, sizeof(nw));
    char *buf = malloc(256);
    if (!buf) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {buf, 0, 256};
    const char *cur = settings_pin();
    if (cur[0] && strcmp(old, cur) != 0) {
        jb_addf(&b, "{\"ok\":false,\"error\":\"当前管理 PIN 不正确\"}");
    } else if (nw[0] && !settings_valid_pin(nw)) {
        jb_addf(&b, "{\"ok\":false,\"error\":\"新 PIN 必须是 4–8 位数字\"}");
    } else if (!settings_set_pin(nw)) {
        jb_addf(&b, "{\"ok\":false,\"error\":\"保存 PIN 失败\"}");
    } else {
        jb_addf(&b, "{\"ok\":true,\"pin_set\":%s}", nw[0] ? "true" : "false");
    }
    send_json(h, "200 OK", buf, b.len);
    free(buf);
}

// ---------------------------------------------------------------------------
// POST /api/ota  (raw firmware.bin in the body)
//
// esp_ota_write erases flash with the cache disabled, and this HTTP thread's
// stack is in PSRAM (airprint.h): the flash calls run on a small task with an
// internal-RAM stack, handed one chunk at a time (the same reason settings.c
// writes NVS that way).
// ---------------------------------------------------------------------------
#define OTA_CHUNK 4096

typedef struct {
    SemaphoreHandle_t cmd, done;
    int op;                       // 0 begin, 1 write, 2 finish, 3 abort
    const uint8_t *data;
    size_t len;
    esp_err_t err;
    bool begun;
    esp_ota_handle_t h;
    const esp_partition_t *part;
} ota_ctx_t;

static void ota_worker(void *arg)
{
    ota_ctx_t *o = arg;
    for (;;) {
        xSemaphoreTake(o->cmd, portMAX_DELAY);
        switch (o->op) {
        case 0:
            o->part = esp_ota_get_next_update_partition(NULL);
            o->begun = false;
            if (!o->part) {
                o->err = ESP_ERR_NOT_FOUND;
            } else {
                o->err = esp_ota_begin(o->part, OTA_WITH_SEQUENTIAL_WRITES, &o->h);
                o->begun = o->err == ESP_OK;
            }
            break;
        case 1:
            o->err = esp_ota_write(o->h, o->data, o->len);
            break;
        case 2: {
            esp_err_t e = esp_ota_end(o->h);
            if (e == ESP_OK)
                e = esp_ota_set_boot_partition(o->part);
            o->err = e;
            break;
        }
        default:
            if (o->begun)
                esp_ota_abort(o->h);
            o->err = ESP_FAIL;
            break;
        }
        xSemaphoreGive(o->done);
        if (o->op == 2 || o->op == 3)
            break;
    }
    vTaskDelete(NULL);
}

static volatile bool s_ota_running;

static void handle_ota(airprint_http_t *h)
{
    if (usb_printer_job_active(0)) {
        send_err(h, "409 Conflict", "打印机正在打印，请等打印结束后再升级");
        return;
    }
    if (s_ota_running) {
        send_err(h, "409 Conflict", "已有升级正在进行");
        return;
    }
    s_ota_running = true;
    ota_ctx_t *o = calloc(1, sizeof(*o));
    char *buf = heap_caps_malloc(OTA_CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf)
        buf = malloc(OTA_CHUNK);
    esp_err_t err = ESP_OK;
    size_t total = 0;
    if (!o || !buf) {
        err = ESP_ERR_NO_MEM;
        goto out_nostart;
    }
    o->cmd = xSemaphoreCreateBinary();
    o->done = xSemaphoreCreateBinary();
    if (!o->cmd || !o->done ||
        xTaskCreate(ota_worker, "ota_worker", 6144, o, 5, NULL) != pdPASS) {
        err = ESP_ERR_NO_MEM;
        goto out_nostart;
    }
    int64_t t0 = esp_timer_get_time();

    o->op = 0;
    xSemaphoreGive(o->cmd);
    xSemaphoreTake(o->done, portMAX_DELAY);
    if (o->err != ESP_OK) {
        ESP_LOGE(TAG, "OTA: begin failed: %s", esp_err_to_name(o->err));
        err = o->err;
        o->op = 3;                 // worker did not begin: it just exits, no abort
        xSemaphoreGive(o->cmd);
        xSemaphoreTake(o->done, portMAX_DELAY);
        goto out_done;
    }
    ESP_LOGI(TAG, "OTA: receiving into %s", o->part->label);
    for (;;) {
        int n = airprint_http_read_body(h, buf, OTA_CHUNK);
        if (n < 0) {
            ESP_LOGE(TAG, "OTA: body read failed after %u bytes", (unsigned)total);
            err = ESP_FAIL;
            break;
        }
        if (n == 0)
            break;
        o->data = (const uint8_t *)buf;
        o->len = (size_t)n;
        o->op = 1;
        xSemaphoreGive(o->cmd);
        xSemaphoreTake(o->done, portMAX_DELAY);
        if (o->err != ESP_OK) {
            ESP_LOGE(TAG, "OTA: write failed: %s", esp_err_to_name(o->err));
            err = o->err;
            break;
        }
        total += (size_t)n;
    }
    if (err == ESP_OK && total < 64 * 1024) {
        ESP_LOGE(TAG, "OTA: image too small (%u bytes)", (unsigned)total);
        err = ESP_ERR_INVALID_SIZE;
    }
    if (err == ESP_OK) {
        o->op = 2;
        xSemaphoreGive(o->cmd);
        xSemaphoreTake(o->done, portMAX_DELAY);
        if (o->err != ESP_OK) {
            ESP_LOGE(TAG, "OTA: image rejected: %s", esp_err_to_name(o->err));
            err = o->err;
        }
    } else {
        o->op = 3;
        xSemaphoreGive(o->cmd);
        xSemaphoreTake(o->done, portMAX_DELAY);
    }

out_done:
    if (o) {
        if (o->cmd)
            vSemaphoreDelete(o->cmd);
        if (o->done)
            vSemaphoreDelete(o->done);
        free(o);
        o = NULL;
    }
out_nostart:
    if (o) {
        if (o->cmd)
            vSemaphoreDelete(o->cmd);
        if (o->done)
            vSemaphoreDelete(o->done);
        free(o);
    }
    free(buf);
    s_ota_running = false;

    char *rb = malloc(256);
    if (!rb) {
        send_err(h, "500 Internal Server Error", "out of memory");
        return;
    }
    jb_t b = {rb, 0, 256};
    if (err == ESP_OK) {
        unsigned ms = (unsigned)((esp_timer_get_time() - t0) / 1000);
        ESP_LOGI(TAG, "OTA: %u bytes OK in %u ms, rebooting", (unsigned)total, ms);
        jb_addf(&b, "{\"ok\":true,\"bytes\":%u,\"ms\":%u}", (unsigned)total, ms);
        send_json(h, "200 OK", rb, b.len);
        free(rb);
        vTaskDelay(pdMS_TO_TICKS(1200));
        esp_restart();
        return;
    }
    const char *msg = err == ESP_ERR_INVALID_SIZE ? "固件文件太小，不是有效的 firmware.bin"
                    : err == ESP_ERR_NO_MEM         ? "内存不足"
                    : err == ESP_ERR_NOT_FOUND      ? "没有可用的 OTA 分区"
                    : err == ESP_ERR_OTA_VALIDATE_FAILED ? "固件校验失败（文件损坏或不是本机固件）"
                    : err == ESP_FAIL && total == 0 ? "上传中断（未收到数据）"
                                                    : "升级失败";
    jb_addf(&b, "{\"ok\":false,\"error\":\"%s\",\"bytes\":%u,\"detail\":\"%s\"}", msg, (unsigned)total,
            esp_err_to_name(err));
    send_json(h, "200 OK", rb, b.len);
    free(rb);
}

// ---------------------------------------------------------------------------
// redirect to the setup page while the AP is up, then routing
// ---------------------------------------------------------------------------
static bool host_is_ours(const char *host)
{
    if (!host || !host[0])
        return true;
    if (!strncmp(host, "192.168.4.1", 11))
        return true;
    // the station's own IP (pairing mode keeps the station up: its page must not redirect)
    char ip[20] = "";
    if (wifi_get_ip(ip, sizeof(ip)) && ip[0]) {
        size_t n = strlen(ip);
        if (!strncmp(host, ip, n) && (host[n] == 0 || host[n] == ':'))
            return true;
    }
    const char *hn = settings_hostname();
    if (strlen(host) >= strlen(hn) && !strncasecmp(host, hn, strlen(hn)))
        return true;
    return false;
}

static void do_restart(void)
{
    vTaskDelay(pdMS_TO_TICKS(350));
    esp_restart();
}

bool maint_http(airprint_http_t *h, const char *method, const char *path)
{
    if (wifi_ap_active() && !host_is_ours(airprint_http_host(h))) {
        static const char redir[] = "<meta http-equiv=\"refresh\" content=\"0;url=http://192.168.4.1/\">";
        airprint_http_send_ex(h, "302 Found", "text/html; charset=utf-8",
                              "Location: http://192.168.4.1/\r\nCache-Control: no-store\r\n",
                              redir, sizeof(redir) - 1);
        return true;
    }

    // split "?query" off the path: routes match the bare path, the optional
    // management PIN rides in ?pin=
    const char *fullpath = path;       // query kept for handlers that read it (e.g. /api/history)
    char pathbuf[128];
    char qpin[12] = "";
    const char *qs = strchr(path, '?');
    if (qs) {
        size_t n = (size_t)(qs - path);
        if (n >= sizeof(pathbuf))
            n = sizeof(pathbuf) - 1;
        memcpy(pathbuf, path, n);
        pathbuf[n] = 0;
        const char *p = qs + 1;
        while (p && *p) {
            if (!strncmp(p, "pin=", 4)) {
                p += 4;
                size_t i = 0;
                while (*p && *p != '&' && i + 1 < sizeof(qpin))
                    qpin[i++] = *p++;
                qpin[i] = 0;
                break;
            }
            p = strchr(p, '&');
            if (p)
                p++;
        }
        path = pathbuf;
    }

    bool get = !strcmp(method, "GET") || !strcmp(method, "HEAD");
    bool post = !strcmp(method, "POST");

    // management PIN (when set): every POST except /api/pin itself needs it
    if (post && strcmp(path, "/api/pin") != 0 && settings_pin()[0] && strcmp(qpin, settings_pin()) != 0) {
        static const char body[] = "{\"ok\":false,\"error\":\"需要管理 PIN\",\"pin_required\":true}";
        airprint_http_send_ex(h, "403 Forbidden", "application/json; charset=utf-8",
                              "Cache-Control: no-store\r\n", body, sizeof(body) - 1);
        return true;
    }

    if (get && (!strcmp(path, "/") || !strcmp(path, "/index.html") || !strcmp(path, "/maint"))) {
        airprint_http_send_ex(h, "200 OK", "text/html; charset=utf-8",
                              "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n",
                              MAINT_HTML, sizeof(MAINT_HTML) - 1);
        return true;
    }
    if (get && !strcmp(path, "/favicon.ico")) {
        airprint_http_send(h, "204 No Content", "image/x-icon", NULL, 0);
        return true;
    }
    if (get && !strcmp(path, "/api/status")) {
        handle_status(h);
        return true;
    }
    if (get && !strcmp(path, "/api/wifi/scan")) {
        char *buf = malloc(3072);
        if (!buf) {
            send_err(h, "500 Internal Server Error", "out of memory");
            return true;
        }
        int n = wifi_scan_json(buf, 3072);
        if (n < 0)
            send_err(h, "500 Internal Server Error", "扫描失败");
        else
            send_json(h, "200 OK", buf, (size_t)n);
        free(buf);
        return true;
    }
    if (post && !strcmp(path, "/api/wifi")) {
        handle_wifi_post(h);
        return true;
    }
    if (post && !strcmp(path, "/api/wifi/clear")) {
        settings_set_wifi("", "");
        settings_set_wifi_backup("", "");
        static const char ok[] = "{\"ok\":true}";
        airprint_http_send_ex(h, "200 OK", "application/json; charset=utf-8", "Cache-Control: no-store\r\n", ok, sizeof(ok) - 1);
        do_restart();
        return true;
    }
    if (post && !strcmp(path, "/api/settings")) {
        handle_settings_post(h);
        return true;
    }
    if (post && !strcmp(path, "/api/settings/defaults")) {
        handle_defaults(h);
        return true;
    }
    if (post && !strcmp(path, "/api/wifi/pairing")) {
        handle_pairing(h);
        return true;
    }
    if (post && !strcmp(path, "/api/wifi/backup")) {
        handle_backup(h);
        return true;
    }
    if (post && !strcmp(path, "/api/pin")) {
        handle_pin(h);
        return true;
    }
    if (post && !strcmp(path, "/api/printer/recheck")) {
        handle_recheck(h);
        return true;
    }
    if (post && !strcmp(path, "/api/printer/testpage")) {
        handle_testpage(h);
        return true;
    }
    if (get && !strcmp(path, "/api/log")) {
        handle_log(h);
        return true;
    }
    if (get && !strcmp(path, "/api/jobs")) {
        handle_jobs(h);
        return true;
    }
    if (get && !strcmp(path, "/api/history")) {
        handle_history(h, fullpath);
        return true;
    }
    if (post && !strcmp(path, "/api/history/clear")) {
        history_clear();
        static const char ok[] = "{\"ok\":true}";
        airprint_http_send_ex(h, "200 OK", "application/json; charset=utf-8", "Cache-Control: no-store\r\n", ok, sizeof(ok) - 1);
        return true;
    }
    if (post && !strcmp(path, "/api/printer/cancel")) {
        handle_cancel(h);
        return true;
    }
    if (post && !strcmp(path, "/api/ota")) {
        handle_ota(h);
        return true;
    }
    if (post && !strcmp(path, "/api/system/reboot")) {
        static const char ok[] = "{\"ok\":true}";
        airprint_http_send_ex(h, "200 OK", "application/json; charset=utf-8", "Cache-Control: no-store\r\n", ok, sizeof(ok) - 1);
        do_restart();
        return true;
    }
    if (post && !strcmp(path, "/api/system/factory-reset")) {
        char body[128];
        if (read_body(h, body, sizeof(body)) < 0)
            body[0] = 0;
        char confirm[16];
        form_get(body, "confirm", confirm, sizeof(confirm));
        if (strcmp(confirm, "RESET") != 0) {
            send_err(h, "400 Bad Request", "请输入 RESET 确认");
            return true;
        }
        settings_clear_all();
        settings_set_wifi("", "");      // factory state: no Wi-Fi, start in the setup AP
        history_clear();                // also wipe the print history
        static const char ok[] = "{\"ok\":true}";
        airprint_http_send_ex(h, "200 OK", "application/json; charset=utf-8", "Cache-Control: no-store\r\n", ok, sizeof(ok) - 1);
        do_restart();
        return true;
    }
    return false;
}
