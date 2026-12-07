#ifndef P8P_AUDIO_COPROC_H
#define P8P_AUDIO_COPROC_H

/*
 * Protocol between the main CPU and the audio coprocessor, a small RV32IMC
 * core in the PICO-8 bitstream that runs src/runtime/audio.c from its own
 * block RAM (src/coproc/firmware.c).  The hardware block and its simulation
 * are in openfpgaCore, src/fpga/targets/pocket/p8audio.
 *
 * Host side (byte offsets from the block's base):
 *   0x0000-0x7fff  coprocessor RAM, written while it is held in reset
 *   0x8000-0x9fff  sound RAM: PICO-8 0x3100 + offset (music and SFX data)
 *   0xa000         CTRL: bit 0 runs the coprocessor
 *   0xa004         write: push a command word; read: free command words
 *   0xa008         read: reply to the last command that has one
 *   0xa00c         read: P8P_COPROC_ID
 *   0xa010         read: replies so far (wraps)
 *   0xa400-0xa7ff  status words written by the coprocessor (P8P_STATUS_*)
 * Coprocessor side:
 *   0x00000-0x07fff  its RAM
 *   0x08000-0x09fff  sound RAM, read-only
 *   0x10000  write: push one 48 kHz output frame (signed 16-bit, mono);
 *            read: free output FIFO slots
 *   0x10004  read: pop a command word (only when 0x10008 says one waits)
 *   0x10008  read: command words waiting
 *   0x1000c  read: cycle counter
 *   0x10010  write: reply (bumps the host's reply count)
 *   0x10400-0x107ff  status words, mirrored to the host
 */

#define P8P_COPROC_ID 0x50384155u          /* "P8AU" */
#define P8P_COPROC_RAM_BYTES 0x8000u
#define P8P_COPROC_SOUND 0x8000u
#define P8P_COPROC_SOUND_PICO8 0x3100u
#define P8P_COPROC_SOUND_BYTES 0x1200u     /* 0x3100-0x42ff */
#define P8P_COPROC_CTRL 0xa000u
#define P8P_COPROC_CMD 0xa004u
#define P8P_COPROC_REPLY 0xa008u
#define P8P_COPROC_IDREG 0xa00cu
#define P8P_COPROC_REPLIES 0xa010u
#define P8P_COPROC_STATUS 0xa400u

/* A command is one header word, (op << 24) | argument word count, then the
 * arguments.  Commands marked "replies" write the reply register once done. */
enum {
    P8P_OP_SFX = 1,        /* sfx, channel, offset, length; replies: channel */
    P8P_OP_MUSIC = 2,      /* pattern, fade_ms, mask */
    P8P_OP_RESET = 3,      /* stop everything; replies 0 */
    P8P_OP_HW = 4,         /* 0x5f40-0x5f43 as one little-endian word */
    P8P_OP_PCM = 5,        /* byte count, then the bytes packed 4 per word;
                              replies: bytes queued */
    P8P_OP_SAVE = 6,       /* replies: state bytes, left in P8P_STATUS_STATE */
    P8P_OP_LOAD = 7,       /* byte count, then the state packed 4 per word;
                              replies: 0 or -1 */
    P8P_OP_GAIN = 8        /* output gain, Q15 (32768 = unity) */
};

/* Status words, refreshed after every synthesized sample. */
enum {
    P8P_STATUS_SFX = 0,        /* 4 words: each channel's SFX or -1 */
    P8P_STATUS_NOTE = 4,       /* 4 words: each channel's note or -1 */
    P8P_STATUS_MUSIC = 8,      /* pattern or -1 */
    P8P_STATUS_MUSIC_COUNT = 9,
    P8P_STATUS_MUSIC_TICKS = 10,
    P8P_STATUS_PCM_QUEUED = 11,
    P8P_STATUS_SAMPLES = 12,   /* synthesized samples so far */
    P8P_STATUS_BUSY = 13,      /* cycles the last sample took */
    P8P_STATUS_STATE = 64,     /* saved state, up to 192 words */
    P8P_STATUS_WORDS = 256
};

#endif
