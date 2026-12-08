/*
 * Performance log for test builds (P8P_PERF_LOG): once a second, one CSV
 * line of the same smoothed timings the Select+X overlay shows, appended
 * to save slot 9 (pico8pocket_9.sav on the SD card, written when the core
 * exits).  It replaces that numbered state slot, so only test builds
 * enable it.
 */
#include "perf_log.h"

#include <stdio.h>
#include <string.h>

#define PERF_LOG_PATH "save:9"
#define PERF_LOG_LIMIT (250u * 1024u)

#ifdef P8P_PERF_COUNTERS
/* mhpmcounter3..10 count these VexiiRiscv events (PerformanceCounterService). */
static const uint32_t counter_events[8] = {
    0x01, /* branches */
    0x02, /* branch mispredictions */
    0x04, /* cycles stalled in the front end */
    0x05, /* cycles stalled in the back end */
    0x11, /* I-cache misses */
    0x12, /* cycles waiting on the I-cache */
    0x19, /* D-cache load misses */
    0x1A, /* cycles waiting on the D-cache */
};
#define CSR_READ(n) ({ uint32_t v_; __asm__ volatile("csrr %0, " #n : "=r"(v_)); v_; })
#define CSR_WRITE(n, v) __asm__ volatile("csrw " #n ", %0" :: "r"(v))
static uint32_t counter_start[10];
static uint64_t counter_sum[10];
static int counters_ready;

static void read_counters(uint32_t out[10]) {
    out[0] = CSR_READ(0xB00);  /* mcycle */
    out[1] = CSR_READ(0xB02);  /* minstret */
    out[2] = CSR_READ(0xB03);
    out[3] = CSR_READ(0xB04);
    out[4] = CSR_READ(0xB05);
    out[5] = CSR_READ(0xB06);
    out[6] = CSR_READ(0xB07);
    out[7] = CSR_READ(0xB08);
    out[8] = CSR_READ(0xB09);
    out[9] = CSR_READ(0xB0A);
}

void p8p_perf_counters_begin(void) {
    if (!counters_ready) {
        CSR_WRITE(0x323, counter_events[0]);  /* mhpmevent3.. */
        CSR_WRITE(0x324, counter_events[1]);
        CSR_WRITE(0x325, counter_events[2]);
        CSR_WRITE(0x326, counter_events[3]);
        CSR_WRITE(0x327, counter_events[4]);
        CSR_WRITE(0x328, counter_events[5]);
        CSR_WRITE(0x329, counter_events[6]);
        CSR_WRITE(0x32A, counter_events[7]);
        CSR_WRITE(0x320, 0u);                 /* mcountinhibit: count all */
        counters_ready = 1;
    }
    read_counters(counter_start);
}

void p8p_perf_counters_end(void) {
    uint32_t now[10];
    if (!counters_ready) return;
    read_counters(now);
    for (int j = 0; j < 10; ++j) counter_sum[j] += (uint32_t)(now[j] - counter_start[j]);
}
#else
void p8p_perf_counters_begin(void) {}
void p8p_perf_counters_end(void) {}
#endif

static uint32_t log_offset;
static uint32_t last_us;
static uint32_t start_us;
static int log_failed;

static void append(const char *text, size_t length) {
    FILE *file;
    if (log_failed || log_offset + length > PERF_LOG_LIMIT)
        return;
    file = fopen(PERF_LOG_PATH, log_offset ? "r+b" : "wb");
    if (!file) {
        log_failed = 1;
        return;
    }
    if (fseek(file, (long)log_offset, SEEK_SET) == 0 &&
        fwrite(text, 1, length, file) == length)
        log_offset += (uint32_t)length;
    else
        log_failed = 1;
    fclose(file);
}

void p8p_perf_log_start(uint32_t now_us) {
    static const char header[] =
        "# pico8pocket performance log: smoothed values as on the overlay\n"
        "t_s,target_fps,logical_fps,visible_fps,divisor,update_ms,draw_ms,"
        "audio_ms,present_ms,period_ms"
#ifdef P8P_PERF_COUNTERS
        ",cycles,instructions,branches,branch_misses,frontend_stall_cycles,"
        "backend_stall_cycles,icache_misses,icache_wait_cycles,"
        "dcache_load_misses,dcache_wait_cycles"
#endif
        "\n";
    log_offset = 0;
    log_failed = 0;
    start_us = last_us = now_us;
    append(header, sizeof(header) - 1);
}

void p8p_perf_log_tick(uint32_t now_us, const p8p_perf_sample_t *s) {
    char line[400];
    int length;
    if (now_us - last_us < 1000000u)
        return;
    last_us = now_us;
    length = snprintf(line, sizeof(line),
                      "%u,%d,%u,%u,%d,%u.%02u,%u.%02u,%u.%02u,%u.%02u,%u.%02u\n",
                      (unsigned)((now_us - start_us) / 1000000u), s->target_fps,
                      s->logical_fps, s->visible_fps, s->divisor,
                      s->update_us / 1000u, (s->update_us % 1000u) / 10u,
                      s->draw_us / 1000u, (s->draw_us % 1000u) / 10u,
                      s->audio_us / 1000u, (s->audio_us % 1000u) / 10u,
                      s->present_us / 1000u, (s->present_us % 1000u) / 10u,
                      s->period_us / 1000u, (s->period_us % 1000u) / 10u);
#ifdef P8P_PERF_COUNTERS
    if (length > 0 && length < (int)sizeof(line)) {
        --length;  /* drop the newline; the counters follow */
        for (int j = 0; j < 10 && length < (int)sizeof(line) - 24; ++j)
            length += snprintf(line + length, sizeof(line) - (size_t)length,
                               ",%llu", (unsigned long long)counter_sum[j]);
        length += snprintf(line + length, sizeof(line) - (size_t)length, "\n");
        memset(counter_sum, 0, sizeof(counter_sum));
    }
#endif
    if (length > 0 && length < (int)sizeof(line))
        append(line, (size_t)length);
}
