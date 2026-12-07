/*
 * Main-CPU driver for the audio coprocessor (include/p8p/audio_coproc.h).
 * The bus accessors are supplied by the caller: MMIO on the Pocket, the
 * Verilator model in tools/coproc-sim.
 */
#include "p8p/audio_coproc_driver.h"

#include <stdlib.h>
#include <string.h>

#include "p8p/audio_coproc.h"

struct p8p_coproc {
    p8p_coproc_bus_t bus;
    uint32_t shadow[P8P_COPROC_SOUND_BYTES / 4];  /* sound RAM as last sent */
    uint32_t hw;                                   /* 0x5f40-0x5f43 as sent */
    int hw_sent;
};

static inline void wr(p8p_coproc_t *c, uint32_t offset, uint32_t value) {
    c->bus.write(c->bus.context, offset, value);
}

static inline uint32_t rd(p8p_coproc_t *c, uint32_t offset) {
    return c->bus.read(c->bus.context, offset);
}

static void push(p8p_coproc_t *c, const uint32_t *words, uint32_t count) {
    uint32_t free_words = 0;
    for (uint32_t i = 0; i < count; ++i) {
        while (!free_words)
            free_words = rd(c, P8P_COPROC_CMD);
        wr(c, P8P_COPROC_CMD, words[i]);
        --free_words;
    }
}

/* Sends a command that replies and waits for the reply.  The coprocessor
 * serves commands between samples, so this takes at most one sample's
 * synthesis (tens of microseconds). */
static uint32_t call(p8p_coproc_t *c, const uint32_t *words, uint32_t count) {
    uint32_t before = rd(c, P8P_COPROC_REPLIES);
    push(c, words, count);
    while (rd(c, P8P_COPROC_REPLIES) == before) {}
    return rd(c, P8P_COPROC_REPLY);
}

#define HEADER(op, words) (((uint32_t)(op) << 24) | (uint32_t)(words))

p8p_coproc_t *p8p_coproc_open(const p8p_coproc_bus_t *bus,
                              const uint8_t *firmware, size_t size) {
    if (!bus || !firmware || size > P8P_COPROC_RAM_BYTES)
        return NULL;
    if (bus->read(bus->context, P8P_COPROC_IDREG) != P8P_COPROC_ID)
        return NULL;
    p8p_coproc_t *c = (p8p_coproc_t *)calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->bus = *bus;
    wr(c, P8P_COPROC_CTRL, 0);  /* hold in reset */
    for (uint32_t i = 0; i < P8P_COPROC_RAM_BYTES; i += 4) {
        uint32_t word = 0;
        for (uint32_t k = 0; k < 4; ++k)
            if (i + k < size)
                word |= (uint32_t)firmware[i + k] << (8 * k);
        wr(c, i, word);
    }
    for (uint32_t i = 0; i < P8P_COPROC_SOUND_BYTES; i += 4)
        wr(c, P8P_COPROC_SOUND + i, 0);
    wr(c, P8P_COPROC_CTRL, 1);
    return c;
}

void p8p_coproc_close(p8p_coproc_t *c) {
    if (!c)
        return;
    wr(c, P8P_COPROC_CTRL, 0);
    free(c);
}

void p8p_coproc_sync(p8p_coproc_t *c, const uint8_t *ram) {
    const uint8_t *sound = ram + P8P_COPROC_SOUND_PICO8;
    for (uint32_t i = 0; i < P8P_COPROC_SOUND_BYTES / 4; ++i) {
        uint32_t word;
        memcpy(&word, sound + 4 * i, 4);
        if (word != c->shadow[i]) {
            c->shadow[i] = word;
            wr(c, P8P_COPROC_SOUND + 4 * i, word);
        }
    }
    uint32_t hw;
    memcpy(&hw, ram + 0x5f40, 4);
    if (hw != c->hw || !c->hw_sent) {
        uint32_t words[2] = {HEADER(P8P_OP_HW, 1), hw};
        push(c, words, 2);
        c->hw = hw;
        c->hw_sent = 1;
    }
}

int p8p_coproc_sfx(p8p_coproc_t *c, const uint8_t *ram, int sfx, int channel,
                   int offset, int length) {
    p8p_coproc_sync(c, ram);
    uint32_t words[5] = {HEADER(P8P_OP_SFX, 4), (uint32_t)sfx, (uint32_t)channel,
                         (uint32_t)offset, (uint32_t)length};
    return (int)call(c, words, 5);
}

void p8p_coproc_music(p8p_coproc_t *c, const uint8_t *ram, int pattern,
                      int fade_ms, int mask) {
    p8p_coproc_sync(c, ram);
    uint32_t words[4] = {HEADER(P8P_OP_MUSIC, 3), (uint32_t)pattern,
                         (uint32_t)fade_ms, (uint32_t)mask};
    push(c, words, 4);
}

void p8p_coproc_reset(p8p_coproc_t *c, const uint8_t *ram) {
    uint32_t words[1] = {HEADER(P8P_OP_RESET, 0)};
    call(c, words, 1);
    c->hw_sent = 0;
    p8p_coproc_sync(c, ram);
}

void p8p_coproc_set_gain(p8p_coproc_t *c, int gain_q15) {
    uint32_t words[2] = {HEADER(P8P_OP_GAIN, 1), (uint32_t)gain_q15};
    push(c, words, 2);
}

int p8p_coproc_status(p8p_coproc_t *c, int word) {
    return (int)rd(c, P8P_COPROC_STATUS + 4u * (uint32_t)word);
}

static uint32_t call_with_bytes(p8p_coproc_t *c, int op, const uint8_t *bytes,
                                uint32_t count) {
    uint32_t words[2 + 192];
    uint32_t n = (count + 3) / 4;
    if (n > 192) {
        n = 192;
        count = 4 * n;
    }
    words[0] = HEADER(op, n + 1);
    words[1] = count;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t word = 0;
        for (uint32_t k = 0; k < 4 && 4 * i + k < count; ++k)
            word |= (uint32_t)bytes[4 * i + k] << (8 * k);
        words[2 + i] = word;
    }
    return call(c, words, n + 2);
}

int p8p_coproc_pcm_push(p8p_coproc_t *c, const uint8_t *samples, int count) {
    int queued = 0;
    while (queued < count) {
        uint32_t chunk = (uint32_t)(count - queued);
        if (chunk > 512) chunk = 512;
        uint32_t taken = call_with_bytes(c, P8P_OP_PCM, samples + queued, chunk);
        queued += (int)taken;
        if (taken < chunk)
            break;
    }
    return queued;
}

int p8p_coproc_save_state(p8p_coproc_t *c, void *destination, size_t size) {
    uint32_t words[1] = {HEADER(P8P_OP_SAVE, 0)};
    uint32_t saved = call(c, words, 1);
    if (!saved || saved != size)
        return -1;
    uint8_t *out = (uint8_t *)destination;
    for (uint32_t i = 0; i < saved; i += 4) {
        uint32_t word = rd(c, P8P_COPROC_STATUS + 4u * (P8P_STATUS_STATE + i / 4));
        for (uint32_t k = 0; k < 4 && i + k < saved; ++k)
            out[i + k] = (uint8_t)(word >> (8 * k));
    }
    return 0;
}

int p8p_coproc_load_state(p8p_coproc_t *c, const uint8_t *ram,
                          const void *source, size_t size) {
    if (size > 4u * 192u)
        return -1;
    p8p_coproc_sync(c, ram);
    return (int)call_with_bytes(c, P8P_OP_LOAD, (const uint8_t *)source,
                                (uint32_t)size);
}
