#include "history.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "history";

#define HIST_NS "hist"      // own namespace (factory reset clears it explicitly)
#define HIST_Q 8
#define EPOCH_VALID 1700000000

// Every NVS access (read AND write) runs on this worker: NVS goes through
// esp_flash_read/esp_flash_write, and the SPI flash driver disables the cache
// around both, which asserts if the calling task's stack is in PSRAM (the
// HTTP connection threads run on PSRAM stacks). The worker's stack is in
// internal RAM.
typedef struct {
    uint8_t op;             // 0 = add rec, 1 = clear, 2 = list (see s_req)
    hist_rec_t rec;         // op 0
} hist_msg_t;

static QueueHandle_t s_q;
static SemaphoreHandle_t s_clear_done, s_list_lock, s_list_done;
static bool s_inited;

// list request (guarded by s_list_lock; the worker reads it)
static struct {
    hist_rec_t *out;
    int max, offset;
    int count, total;
} s_req;

static void hist_key(char *key, size_t n, uint32_t id)
{
    snprintf(key, n, "r%02lu", (unsigned long)((id - 1) % HIST_MAX));
}

// Reads the newest entries: worker only.
static void hist_read(hist_rec_t *out, int max, int offset, int *count, int *total)
{
    *count = 0;
    *total = 0;
    nvs_handle_t h;
    if (nvs_open(HIST_NS, NVS_READONLY, &h) != ESP_OK)
        return;
    uint32_t nid = 0;
    nvs_get_u32(h, "nid", &nid);
    if (nid < 2) {
        nvs_close(h);
        return;
    }
    uint32_t stored = nid - 1;
    uint32_t total_ = stored < HIST_MAX ? stored : HIST_MAX;
    *total = (int)total_;
    int n = 0;
    for (int i = offset; i < (int)total_ && n < max; i++) {
        uint32_t id = nid - 1 - (uint32_t)i;
        char key[8];
        hist_key(key, sizeof(key), id);
        hist_rec_t r;
        size_t len = sizeof(r);
        if (nvs_get_blob(h, key, &r, &len) == ESP_OK && len == sizeof(r) && r.id == id)
            out[n++] = r;
        else
            break;          // should not happen: stop instead of leaving a gap
    }
    nvs_close(h);
    *count = n;
}

// The worker task: internal-RAM stack, all flash/NVS work happens here.
static void hist_worker(void *arg)
{
    (void)arg;
    hist_msg_t m;
    for (;;) {
        if (xQueueReceive(s_q, &m, portMAX_DELAY) != pdTRUE)
            continue;
        if (m.op == 2) {            // list: only reads
            hist_read(s_req.out, s_req.max, s_req.offset, &s_req.count, &s_req.total);
            xSemaphoreGive(s_list_done);
            continue;
        }
        nvs_handle_t h;
        esp_err_t e = nvs_open(HIST_NS, NVS_READWRITE, &h);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "nvs open: %s", esp_err_to_name(e));
            if (m.op == 1)
                xSemaphoreGive(s_clear_done);
            continue;
        }
        if (m.op == 1) {
            e = nvs_erase_all(h);
            if (e == ESP_OK)
                e = nvs_commit(h);
            ESP_LOGI(TAG, "cleared: %s", esp_err_to_name(e));
            nvs_close(h);
            xSemaphoreGive(s_clear_done);
            continue;
        }
        uint32_t nid = 0;
        nvs_get_u32(h, "nid", &nid);
        if (nid == 0)
            nid = 1;
        char key[8];
        hist_key(key, sizeof(key), nid);
        m.rec.id = nid;
        e = nvs_set_blob(h, key, &m.rec, sizeof(m.rec));
        if (e == ESP_OK)
            e = nvs_set_u32(h, "nid", nid + 1);
        if (e == ESP_OK)
            e = nvs_commit(h);
        if (e == ESP_OK) {
            ESP_LOGI(TAG, "job #%lu saved (src %u, state %u, %u pages, %lu ms)", (unsigned long)nid,
                     m.rec.source, m.rec.state, m.rec.pages, (unsigned long)m.rec.dur_ms);
        } else {
            ESP_LOGW(TAG, "save job #%lu failed: %s", (unsigned long)nid, esp_err_to_name(e));
        }
        nvs_close(h);
    }
}

void history_init(void)
{
    if (s_inited)
        return;
    s_q = xQueueCreate(HIST_Q, sizeof(hist_msg_t));
    s_clear_done = xSemaphoreCreateBinary();
    s_list_done = xSemaphoreCreateBinary();
    s_list_lock = xSemaphoreCreateMutex();
    if (!s_q || !s_clear_done || !s_list_done || !s_list_lock) {
        ESP_LOGW(TAG, "no memory for the history objects");
        return;
    }
    if (xTaskCreate(hist_worker, "hist_wr", 4096, NULL, 3, NULL) != pdPASS) {
        ESP_LOGW(TAG, "cannot start the history task");
        return;
    }
    s_inited = true;
}

void history_add(uint8_t source, uint8_t state, const char *name, int pages, uint32_t bytes, uint32_t dur_ms)
{
    if (!s_inited)
        return;
    hist_msg_t m;
    memset(&m, 0, sizeof(m));
    m.op = 0;
    time_t now = time(NULL);
    m.rec.ts = now > EPOCH_VALID ? (uint32_t)now : 0;
    m.rec.up = (uint32_t)(esp_timer_get_time() / 1000000);
    m.rec.dur_ms = dur_ms;
    m.rec.bytes = bytes;
    m.rec.pages = pages < 0 ? 0 : (pages > 0xffff ? 0xffff : (uint16_t)pages);
    m.rec.source = source;
    m.rec.state = state;
    if (name && name[0]) {
        size_t n = strlen(name);
        if (n >= sizeof(m.rec.name)) {
            n = sizeof(m.rec.name) - 1;
            // do not cut a UTF-8 character in half
            while (n > 0 && ((unsigned char)name[n] & 0xc0) == 0x80)
                n--;
        }
        memcpy(m.rec.name, name, n);
        m.rec.name[n] = 0;
    }
    if (xQueueSend(s_q, &m, 0) != pdTRUE)
        ESP_LOGW(TAG, "queue full, job not recorded");
}

void history_clear(void)
{
    if (!s_inited)
        return;
    xSemaphoreTake(s_clear_done, 0);    // drop a stale completion
    hist_msg_t m;
    memset(&m, 0, sizeof(m));
    m.op = 1;
    if (xQueueSend(s_q, &m, 0) != pdTRUE) {
        ESP_LOGW(TAG, "queue full, clear skipped");
        return;
    }
    // wait for the erase: a factory reset restarts right after this
    if (xSemaphoreTake(s_clear_done, pdMS_TO_TICKS(2000)) != pdTRUE)
        ESP_LOGW(TAG, "clear timed out");
}

int history_list(hist_rec_t *out, int max, int offset, int *total)
{
    if (total)
        *total = 0;
    if (!s_inited || max <= 0 || offset < 0)
        return 0;
    if (xSemaphoreTake(s_list_lock, pdMS_TO_TICKS(3000)) != pdTRUE)
        return 0;
    xSemaphoreTake(s_list_done, 0);     // drop a stale reply
    s_req.out = out;
    s_req.max = max;
    s_req.offset = offset;
    s_req.count = 0;
    s_req.total = 0;
    hist_msg_t m;
    memset(&m, 0, sizeof(m));
    m.op = 2;
    int rc = 0;
    if (xQueueSend(s_q, &m, pdMS_TO_TICKS(500)) == pdTRUE &&
        xSemaphoreTake(s_list_done, pdMS_TO_TICKS(2000)) == pdTRUE) {
        rc = s_req.count;
        if (total)
            *total = s_req.total;
    } else {
        ESP_LOGW(TAG, "list request timed out");
    }
    xSemaphoreGive(s_list_lock);
    return rc;
}
