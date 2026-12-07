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
        "audio_ms,present_ms,period_ms\n";
    log_offset = 0;
    log_failed = 0;
    start_us = last_us = now_us;
    append(header, sizeof(header) - 1);
}

void p8p_perf_log_tick(uint32_t now_us, const p8p_perf_sample_t *s) {
    char line[160];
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
    if (length > 0 && length < (int)sizeof(line))
        append(line, (size_t)length);
}
