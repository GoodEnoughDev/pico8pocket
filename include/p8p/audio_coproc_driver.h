#ifndef P8P_AUDIO_COPROC_DRIVER_H
#define P8P_AUDIO_COPROC_DRIVER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Word accessors for the coprocessor block, offsets as in audio_coproc.h. */
typedef struct p8p_coproc_bus {
    uint32_t (*read)(void *context, uint32_t offset);
    void (*write)(void *context, uint32_t offset, uint32_t value);
    void *context;
} p8p_coproc_bus_t;

typedef struct p8p_coproc p8p_coproc_t;

/* NULL when no coprocessor answers or the firmware does not fit. */
p8p_coproc_t *p8p_coproc_open(const p8p_coproc_bus_t *bus,
                              const uint8_t *firmware, size_t size);
void p8p_coproc_close(p8p_coproc_t *coproc);
/* Sends sound RAM words and 0x5f40-0x5f43 that changed since last time. */
void p8p_coproc_sync(p8p_coproc_t *coproc, const uint8_t *ram);
int p8p_coproc_sfx(p8p_coproc_t *coproc, const uint8_t *ram, int sfx,
                   int channel, int offset, int length);
void p8p_coproc_music(p8p_coproc_t *coproc, const uint8_t *ram, int pattern,
                      int fade_ms, int mask);
void p8p_coproc_reset(p8p_coproc_t *coproc, const uint8_t *ram);
void p8p_coproc_set_gain(p8p_coproc_t *coproc, int gain_q15);
/* A P8P_STATUS_* word. */
int p8p_coproc_status(p8p_coproc_t *coproc, int word);
int p8p_coproc_pcm_push(p8p_coproc_t *coproc, const uint8_t *samples,
                        int count);
int p8p_coproc_save_state(p8p_coproc_t *coproc, void *destination,
                          size_t size);
int p8p_coproc_load_state(p8p_coproc_t *coproc, const uint8_t *ram,
                          const void *source, size_t size);

#ifdef __cplusplus
}
#endif

#endif
