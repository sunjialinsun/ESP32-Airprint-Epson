// Print history: the last HIST_MAX finished jobs (AirPrint and local test
// pages), kept in NVS so they survive a reboot.
//
// history_add() only queues the record; a small worker task with an
// INTERNAL-RAM stack writes NVS (flash writes disable the cache, so the
// caller's stack must not be in PSRAM; HTTP threads run on PSRAM stacks).
#pragma once

#include <stdint.h>

#define HIST_MAX 50

// where the job came from (stored in NVS: do not renumber)
enum {
    HIST_SRC_AIRPRINT = 1,
    HIST_SRC_WEB_TEST = 2,      // test page from the maintenance page
    HIST_SRC_BTN_TEST = 3,      // test page from the BOOT button (twice)
};

// how it ended (stored in NVS: do not renumber)
enum {
    HIST_DONE = 1,              // completed
    HIST_CANCELED = 2,          // canceled by the user
    HIST_FAILED = 3,            // aborted / error
};

typedef struct {
    uint32_t id;                // 1, 2, 3 ... (resets on clear)
    uint32_t ts;                // epoch seconds at completion, 0 if time not synced
    uint32_t up;                // uptime seconds at completion (fallback display)
    uint32_t dur_ms;            // time spent printing
    uint32_t bytes;             // data sent / received
    uint16_t pages;
    uint8_t source;             // HIST_SRC_*
    uint8_t state;              // HIST_DONE / HIST_CANCELED / HIST_FAILED
    char name[40];              // job name (AirPrint), empty for test pages
} hist_rec_t;

void history_init(void);

// Queue a finished job (non-blocking, safe from any task). name may be NULL.
void history_add(uint8_t source, uint8_t state, const char *name, int pages, uint32_t bytes, uint32_t dur_ms);

// Newest first. Copies up to max records starting at offset into out; *total
// gets the number of stored records. Returns the number written.
int history_list(hist_rec_t *out, int max, int offset, int *total);

// Erase all records (asynchronous, like history_add).
void history_clear(void);
