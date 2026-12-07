/*
 * Audio coprocessor firmware: the PICO-8 synthesizer (src/runtime/audio.c)
 * on its own RV32IMC core.  It keeps the output FIFO topped up one
 * synthesized sample (two 48 kHz frames) at a time and serves commands from
 * the main CPU in between.  Protocol: include/p8p/audio_coproc.h.
 */
#include <stdint.h>
#include "p8p/audio.h"
#include "p8p/audio_coproc.h"

#define IO(offset) (*(volatile uint32_t *)(0x10000u + (offset)))
#define OUT_FIFO IO(0x00)
#define CMD_POP IO(0x04)
#define CMD_COUNT IO(0x08)
#define CYCLES IO(0x0c)
#define REPLY IO(0x10)
#define STATUS ((volatile int32_t *)0x10400u)

static uint8_t hw_registers[4];
static int32_t gain_q15 = 32768;

static uint32_t pop(void) {
    while (!CMD_COUNT) {}
    return CMD_POP;
}

/* count bytes packed four to a word, little-endian, into buffer. */
static void pop_bytes(uint8_t *buffer, uint32_t count) {
    for (uint32_t i = 0; i < count; i += 4) {
        uint32_t word = pop();
        for (uint32_t k = 0; k < 4 && i + k < count; ++k)
            buffer[i + k] = (uint8_t)(word >> (8 * k));
    }
}

static void serve(p8p_audio_t *audio, uint8_t *ram) {
    static uint8_t bytes[768];
    while (CMD_COUNT) {
        uint32_t header = CMD_POP;
        uint32_t op = header >> 24, words = header & 0xffff;
        switch (op) {
        case P8P_OP_SFX: {
            int32_t sfx = (int32_t)pop(), channel = (int32_t)pop();
            int32_t offset = (int32_t)pop(), length = (int32_t)pop();
            REPLY = (uint32_t)p8p_audio_sfx(audio, sfx, channel, offset, length);
            break;
        }
        case P8P_OP_MUSIC: {
            int32_t pattern = (int32_t)pop(), fade = (int32_t)pop();
            int32_t mask = (int32_t)pop();
            p8p_audio_music(audio, pattern, fade, mask);
            break;
        }
        case P8P_OP_RESET:
            p8p_audio_reset(audio, ram);
            p8p_audio_set_hw_registers(audio, hw_registers);
            REPLY = 0;
            break;
        case P8P_OP_HW: {
            uint32_t word = pop();
            for (int k = 0; k < 4; ++k)
                hw_registers[k] = (uint8_t)(word >> (8 * k));
            break;
        }
        case P8P_OP_PCM: {
            uint32_t count = pop();
            if (count > sizeof(bytes)) count = sizeof(bytes);
            pop_bytes(bytes, count);
            REPLY = (uint32_t)p8p_audio_pcm_push(audio, bytes, (int)count);
            break;
        }
        case P8P_OP_SAVE: {
            uint32_t size = (uint32_t)p8p_audio_state_size();
            if (size <= sizeof(bytes) && size <= 4u * 192u &&
                p8p_audio_save_state(audio, bytes, size) == 0) {
                for (uint32_t i = 0; i < size; i += 4) {
                    uint32_t word = 0;
                    for (uint32_t k = 0; k < 4 && i + k < size; ++k)
                        word |= (uint32_t)bytes[i + k] << (8 * k);
                    STATUS[P8P_STATUS_STATE + i / 4] = (int32_t)word;
                }
                REPLY = size;
            } else {
                REPLY = 0;
            }
            break;
        }
        case P8P_OP_LOAD: {
            uint32_t count = pop();
            if (count > sizeof(bytes)) count = sizeof(bytes);
            pop_bytes(bytes, count);
            int result = p8p_audio_load_state(audio, ram, bytes, count);
            p8p_audio_set_hw_registers(audio, hw_registers);
            REPLY = (uint32_t)result;
            break;
        }
        case P8P_OP_GAIN:
            gain_q15 = (int32_t)pop();
            break;
        default:  /* unknown: skip its arguments */
            while (words--) pop();
            break;
        }
    }
}

static void publish(p8p_audio_t *audio, uint32_t samples, uint32_t busy) {
    for (int channel = 0; channel < 4; ++channel) {
        STATUS[P8P_STATUS_SFX + channel] = p8p_audio_channel_sfx(audio, channel);
        STATUS[P8P_STATUS_NOTE + channel] = p8p_audio_channel_note(audio, channel);
    }
    STATUS[P8P_STATUS_MUSIC] = p8p_audio_music_pattern(audio);
    STATUS[P8P_STATUS_MUSIC_COUNT] = p8p_audio_music_count(audio);
    STATUS[P8P_STATUS_MUSIC_TICKS] = p8p_audio_music_ticks(audio);
    STATUS[P8P_STATUS_PCM_QUEUED] = p8p_audio_pcm_queued(audio);
    STATUS[P8P_STATUS_SAMPLES] = (int32_t)samples;
    STATUS[P8P_STATUS_BUSY] = (int32_t)busy;
}

int main(void) {
    /* audio.c indexes PICO-8 addresses; only 0x3100-0x42ff are read, and
     * those land in the sound RAM window. */
    uint8_t *ram = (uint8_t *)(uintptr_t)(P8P_COPROC_SOUND - P8P_COPROC_SOUND_PICO8);
    p8p_audio_t *audio = p8p_audio_create(ram);
    if (!audio) {
        STATUS[P8P_STATUS_BUSY] = -1;  /* out of RAM: never runs */
        for (;;) {}
    }
    p8p_audio_set_hw_registers(audio, hw_registers);
    uint32_t samples = 0;
    publish(audio, 0, 0);
    for (;;) {
        serve(audio, ram);
        if (OUT_FIFO < 2)
            continue;
        uint32_t start = CYCLES;
        int16_t frames[4];
        p8p_audio_render(audio, frames, 2);
        int32_t a = frames[0], b = frames[2];
        if (gain_q15 != 32768) {
            a = (a * gain_q15) >> 15;
            b = (b * gain_q15) >> 15;
        }
        OUT_FIFO = (uint32_t)(uint16_t)a;
        OUT_FIFO = (uint32_t)(uint16_t)b;
        publish(audio, ++samples, CYCLES - start);
    }
}
