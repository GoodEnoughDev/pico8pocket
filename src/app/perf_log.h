#ifndef P8P_PERF_LOG_H
#define P8P_PERF_LOG_H

#include <stdint.h>

typedef struct p8p_perf_sample {
    int target_fps;
    unsigned logical_fps;
    unsigned visible_fps;
    int divisor;
    uint32_t update_us, draw_us, audio_us, present_us, period_us;
} p8p_perf_sample_t;

void p8p_perf_log_start(uint32_t now_us);
void p8p_perf_log_tick(uint32_t now_us, const p8p_perf_sample_t *sample);

#endif
