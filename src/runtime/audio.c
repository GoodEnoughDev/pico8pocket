#include "p8p/audio.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
#define P8P_STATIC_ASSERT static_assert
#else
#define P8P_STATIC_ASSERT _Static_assert
#endif

#define P8P_AUDIO_CHANNELS 4
/* Output rate.  Voices are synthesized at half of it, close to PICO-8's own
 * 22050 Hz, and each synthesized sample is interpolated to two outputs; this
 * halves the per-channel work. */
#define P8P_AUDIO_RATE 48000u
#define P8P_SYNTH_RATE 24000u
#define P8P_SFX_BASE 0x3200u
#define P8P_MUSIC_BASE 0x3100u
#define P8P_SFX_BYTES 68u
/* Waveforms run at 16384 to PICO-8's unit amplitude, so a triangle is +/-8192
 * and a square +/-4096 through the effects.  PICO-8's output is 63/32 of that
 * (a full-volume triangle peaks at about 16120).  Applied to the summed voices
 * rather than to each voice so the 16-bit reverb lines keep their headroom and
 * nothing clips before the mix. */
#define P8P_VOICE_GAIN_Q5 63

typedef struct p8p_audio_channel {
    int sfx;
    int end_note;
    uint8_t note;
    uint8_t is_music;
    uint8_t can_loop;
    uint8_t waveform;
    uint8_t effect;
    uint8_t key;
    uint8_t previous_key;
    uint8_t volume;
    uint8_t previous_volume;
    uint32_t phase;
    uint32_t noise;
    uint32_t note_samples;
    uint32_t sample_in_note;
    int32_t increment;
    int32_t increment_step;
    int32_t volume_q16;
    int32_t volume_step;
    uint32_t vibrato_phase;
} p8p_audio_channel_t;

/* PCM samples buffered from serial(0x808), about 0.74 s at 5512.5 Hz. */
#define P8P_PCM_CAPACITY 4096u
/* 5512.5 / 24000 as a 32-bit phase step. */
#define P8P_PCM_STEP 986501120u

/* PICO-8 reverb delays are 366 and 732 samples at 22050 Hz. */
#define P8P_REVERB_SHORT 398
#define P8P_REVERB_LONG 797

typedef struct p8p_biquad {
    int32_t x1, x2, y1, y2;  /* Q8 */
} p8p_biquad_t;

/*
 * Per-channel state added for custom instruments and SFX filters.  It is
 * deliberately kept out of saved states (p8p_audio_state_size() stops before
 * it) so existing state files keep loading; after a load an instrument simply
 * restarts on its parent's next note and filter memory starts silent.
 */
typedef struct p8p_audio_extra {
    p8p_audio_channel_t instrument;  /* SFX 0-7 played as an instrument */
    int seen_sfx;
    int seen_note;
    uint8_t parent_custom;
    uint8_t last_instrument;
    uint8_t last_key;
    uint8_t odd_period;              /* saw buzz alternates whole periods */
    int32_t factor_increment;        /* parent pitch the cached factor is for */
    uint32_t factor_q16;
    uint32_t detune_phase;
    uint32_t phaser_lag;             /* second phaser triangle falls behind */
    int32_t noise_level;             /* noise low-pass state, Q24 */
    int32_t noise_increment;         /* pitch noise_keep is for */
    uint32_t noise_keep;             /* 1 / (1 + scale), Q16 */
    uint8_t noise_key;               /* key + 1 of noise_gain; 0 = none yet */
    int32_t noise_gain;              /* output gain for the key */
    uint8_t tail_filters;            /* filters of the sound now ending */
    uint16_t effects_left;           /* silent samples until echoes drain */
    int32_t applied_volume;          /* volume of the last sample played */
    int32_t ramp_offset;             /* applied minus target, closing */
    int32_t ramp_step;
    uint32_t ramp_left;
    int32_t last_value;              /* channel output of the last sample */
    uint8_t last_waveform;
    int32_t joint_from;              /* last output before a waveform change */
    uint32_t joint_left;
    uint16_t reverb_short_slot;      /* next slot of each delay line */
    uint16_t reverb_long_slot;
    int16_t reverb_short[P8P_REVERB_SHORT];
    int16_t reverb_long[P8P_REVERB_LONG];
    p8p_biquad_t damp1;
    p8p_biquad_t damp2;
} p8p_audio_extra_t;

struct p8p_audio {
    uint8_t *ram;
    p8p_audio_channel_t channels[P8P_AUDIO_CHANNELS];
    int music_pattern;
    int music_count;
    uint8_t music_mask;
    uint32_t music_samples_remaining;
    int32_t music_volume_q24;
    int32_t music_fade_step;
    /* Not serialized; see p8p_audio_extra_t. */
    p8p_audio_extra_t extra[P8P_AUDIO_CHANNELS];
    /* PCM stream from serial(0x808); also not serialized. */
    uint8_t pcm[P8P_PCM_CAPACITY];
    uint32_t pcm_read;
    uint32_t pcm_count;
    uint32_t pcm_phase;
    /* Output interpolation: the last synthesized sample, and whether the
     * next output frame is the second of its pair.  Not serialized. */
    int32_t held_sample;
    uint8_t second_output;
    /* PICO-8 0x5f40-0x5f43; ram + 0x5f40 unless set elsewhere (the audio
     * coprocessor gets them by command). */
    const uint8_t *hw;
};

/* 440 * 2^((key - 33) / 12), converted to a 32-bit phase step at 48 kHz;
 * NOTE_INCREMENT doubles it for the 24 kHz synthesis rate. */
static const uint32_t note_increment[64] = {
    5852465u, 6200470u, 6569170u, 6959793u, 7373644u, 7812103u, 8276635u, 8768789u,
    9290209u, 9842633u, 10427907u, 11047982u, 11704930u, 12400941u, 13138339u, 13919586u,
    14747287u, 15624207u, 16553270u, 17537579u, 18580418u, 19685267u, 20855814u, 22095965u,
    23409859u, 24801882u, 26276679u, 27839171u, 29494575u, 31248413u, 33106541u, 35075158u,
    37160835u, 39370534u, 41711627u, 44191930u, 46819719u, 49603764u, 52553357u, 55678342u,
    58989149u, 62496826u, 66213081u, 70150316u, 74321671u, 78741067u, 83423255u, 88383859u,
    93639437u, 99207528u, 105106715u, 111356685u, 117978298u, 124993653u, 132426162u, 140300631u,
    148643341u, 157482134u, 166846509u, 176767719u, 187278874u, 198415056u, 210213429u, 222713370u
};

#define NOTE_INCREMENT(key) ((int32_t)(note_increment[key] << 1))

static uint8_t *sfx_data(p8p_audio_t *audio, int sfx) {
    return audio->ram + P8P_SFX_BASE + (unsigned)sfx * P8P_SFX_BYTES;
}

static uint32_t samples_per_note(uint8_t speed) {
    uint32_t actual_speed = speed ? speed : 1u;
    return (actual_speed * 183u * P8P_SYNTH_RATE + 11025u) / 22050u;
}

static int last_audible_note(const uint8_t *sfx) {
    int last = 0;
    for (int note = 0; note < 32; ++note)
        if ((sfx[note * 2 + 1] >> 1) & 7)
            last = note + 1;
    return last;
}

static void stop_channel(p8p_audio_channel_t *channel) {
    channel->sfx = -1;
    channel->volume_q16 = 0;
    channel->volume_step = 0;
}

static void configure_note(p8p_audio_t *audio, p8p_audio_channel_t *channel) {
    uint8_t *sfx;
    uint8_t low;
    uint8_t high;
    int32_t target_increment;
    int32_t target_volume;

    if (channel->sfx < 0 || channel->note >= channel->end_note) {
        stop_channel(channel);
        return;
    }
    sfx = sfx_data(audio, channel->sfx);
    low = sfx[channel->note * 2];
    high = sfx[channel->note * 2 + 1];
    channel->key = low & 0x3f;
    channel->volume = (high >> 1) & 7;
    channel->effect = (high >> 4) & 7;
    channel->note_samples = samples_per_note(sfx[65]);
    channel->sample_in_note = 0;
    if (!channel->volume) {
        /* A silent note keeps the last waveform and pitch, so the fade out
         * at its start finishes that sound instead of switching to another. */
        channel->volume_q16 = 0;
        channel->increment_step = 0;
        channel->volume_step = 0;
        return;
    }
    channel->waveform = (uint8_t)(((low >> 6) | ((high & 1) << 2)) & 7);
    target_increment = NOTE_INCREMENT(channel->key);
    target_volume = (int32_t)channel->volume << 16;
    channel->increment_step = 0;
    channel->volume_step = 0;

    switch (channel->effect) {
    case 1: /* slide from the previous note */
        channel->increment = NOTE_INCREMENT(channel->previous_key);
        channel->increment_step =
            (target_increment - channel->increment) / (int32_t)channel->note_samples;
        channel->volume_q16 = channel->previous_volume ?
            (int32_t)channel->previous_volume << 16 : target_volume;
        channel->volume_step =
            (target_volume - channel->volume_q16) / (int32_t)channel->note_samples;
        break;
    case 3: /* drop */
        channel->increment = target_increment;
        channel->increment_step = -target_increment / (int32_t)channel->note_samples;
        channel->volume_q16 = target_volume;
        break;
    case 4: /* fade in */
        channel->increment = target_increment;
        channel->volume_q16 = 0;
        channel->volume_step = target_volume / (int32_t)channel->note_samples;
        break;
    case 5: /* fade out */
        channel->increment = target_increment;
        channel->volume_q16 = target_volume;
        channel->volume_step = -target_volume / (int32_t)channel->note_samples;
        break;
    default:
        channel->increment = target_increment;
        channel->volume_q16 = target_volume;
        break;
    }
}

static void advance_note(p8p_audio_t *audio, p8p_audio_channel_t *channel) {
    uint8_t *sfx;
    uint8_t loop_start;
    uint8_t loop_end;

    if (channel->sfx < 0)
        return;
    channel->previous_key = channel->key;
    channel->previous_volume = channel->volume;
    ++channel->note;
    sfx = sfx_data(audio, channel->sfx);
    loop_start = sfx[66];
    loop_end = sfx[67];
    if (channel->can_loop && loop_end > loop_start && channel->note >= loop_end)
        channel->note = loop_start;
    if (channel->note >= channel->end_note) {
        stop_channel(channel);
        return;
    }
    configure_note(audio, channel);
}

static void launch_sfx(p8p_audio_t *audio, int sfx_index, int channel_index,
                       int offset, int length, int is_music) {
    p8p_audio_channel_t *channel = &audio->channels[channel_index];
    uint8_t *sfx = sfx_data(audio, sfx_index);
    int end_note = 32;

    if (length > 0 && !is_music && offset + length < end_note)
        end_note = offset + length;
    if (!is_music && sfx[67] <= sfx[66]) {
        int audible_end = last_audible_note(sfx);
        if (sfx[67] == 0 && sfx[66] > 0 && sfx[66] < end_note)
            end_note = sfx[66];
        else if (audible_end < end_note)
            end_note = audible_end;
    }

    memset(channel, 0, sizeof(*channel));
    channel->sfx = sfx_index;
    channel->note = (uint8_t)(offset < 0 ? 0 : offset);
    channel->end_note = end_note;
    channel->is_music = (uint8_t)is_music;
    channel->can_loop = 1;
    channel->previous_key = 24;
    channel->noise = 0x9e3779b9u ^ (uint32_t)(channel_index * 0x10203u);
    configure_note(audio, channel);
}

static uint32_t pattern_duration_samples(p8p_audio_t *audio, int pattern) {
    const uint8_t *song = audio->ram + P8P_MUSIC_BASE + (unsigned)pattern * 4u;
    int duration_looping = -1;
    int duration_nonlooping = -1;

    for (int channel = 0; channel < 4; ++channel) {
        int index = song[channel] & 0x7f;
        uint8_t *sfx;
        int end_note;
        int duration;
        if (index & 0x40)
            continue;
        sfx = sfx_data(audio, index & 0x3f);
        if (sfx[67] > sfx[66]) {
            duration = 32 * (sfx[65] ? sfx[65] : 1);
            if (duration > duration_looping) duration_looping = duration;
        } else {
            end_note = (sfx[67] == 0 && sfx[66] > 0) ? sfx[66] : 32;
            duration_nonlooping = end_note * (sfx[65] ? sfx[65] : 1);
            break;
        }
    }
    int units = duration_nonlooping > 0 ? duration_nonlooping : duration_looping;
    if (units <= 0) units = 32;
    return (uint32_t)(((uint64_t)(unsigned)units * 183u * P8P_SYNTH_RATE + 11025u) /
                      22050u);
}

static void start_music_pattern(p8p_audio_t *audio, int pattern) {
    const uint8_t *song;

    for (int channel = 0; channel < 4; ++channel)
        if (audio->channels[channel].is_music)
            stop_channel(&audio->channels[channel]);
    /* A pattern with all four channels disabled ends the music. */
    if (pattern >= 0 && pattern <= 63) {
        song = audio->ram + P8P_MUSIC_BASE + (unsigned)pattern * 4u;
        if (song[0] & song[1] & song[2] & song[3] & 0x40)
            pattern = -1;
    }
    if (pattern < 0 || pattern > 63) {
        audio->music_pattern = -1;
        audio->music_samples_remaining = 0;
        return;
    }

    audio->music_pattern = pattern;
    audio->music_samples_remaining = pattern_duration_samples(audio, pattern);
    song = audio->ram + P8P_MUSIC_BASE + (unsigned)pattern * 4u;
    for (int channel = 0; channel < 4; ++channel) {
        int sfx = song[channel] & 0x7f;
        if (!(sfx & 0x40) && !(audio->music_mask & (1u << channel)))
            launch_sfx(audio, sfx & 0x3f, channel, 0, 0, 1);
    }
}

static void advance_music(p8p_audio_t *audio) {
    const uint8_t *song;
    int next;

    if (audio->music_pattern < 0)
        return;
    song = audio->ram + P8P_MUSIC_BASE + (unsigned)audio->music_pattern * 4u;
    if (song[2] & 0x80) {
        start_music_pattern(audio, -1);
        audio->music_count = -1;
        return;
    }
    next = audio->music_pattern + 1;
    if (song[1] & 0x80) {
        next = audio->music_pattern;
        while (next > 0 && !(audio->ram[P8P_MUSIC_BASE + (unsigned)next * 4u] & 0x80))
            --next;
    }
    ++audio->music_count;
    start_music_pattern(audio, next > 63 ? -1 : next);
}

static int32_t triangle(uint32_t phase) {
    uint32_t position = phase >> 16;
    int32_t ramp = position < 32768u ? (int32_t)position : (int32_t)(65535u - position);
    return (ramp - 16384) >> 1;
}

/* Stateless waveforms 0-5 and 7 (noise needs per-voice state). */
static inline __attribute__((always_inline)) int32_t basic_waveform(
    int waveform, uint32_t phase) {
    int32_t sample, position;
    switch (waveform) {
    case 0: /* triangle */
        return triangle(phase);
    case 1: /* tilted saw: up for 7/8 of the period, then back down */
        position = (int32_t)(phase >> 16);
        return position < 57344 ? ((position * 18725) >> 16) - 8192 :
                                  8192 - (position - 57344) * 2;
    case 2: /* saw, peak 0.3265 */
        return ((int16_t)(phase >> 16) * 10699) >> 16;
    case 3: /* square */
        return (phase & 0x80000000u) ? -4096 : 4096;
    case 4: /* pulse */
        return (phase < 0x51000000u) ? 4096 : -4096;
    case 5: /* organ: two triangle lobes, peaks 1/3 and 1/9, in units of 1/36 */
        position = (int32_t)(phase >> 16);
        sample = position < 32768 ? 196608 - abs(position * 24 - 393216) :
                                    65536 - abs(position * 16 - 786432);
        return (sample * 3641) >> 17;
    case 7: /* phaser */
        return (2 * triangle(phase) + triangle(phase)) / 3;
    default:
        return 0;
    }
}

/* x / 110 for every uint32 x, without the hardware divide. */
static inline uint32_t divide_by_110(uint32_t x) {
    return (uint32_t)(((uint64_t)(x >> 1) * 156180629u) >> 33);
}

/*
 * The "buzz" SFX filter reshapes each waveform.  Shapes from zepto8 via
 * Fake-08 (WTFPL), measured from PICO-8 exports, here in fixed point with
 * p = t in Q16 and edges placed on the full phase; each stays within 3
 * of the float formula, or 10 beside a corner.  Results are scaled to the amplitude
 * of this engine's plain waveform of the same kind.  All integer, so the
 * FPGA synth (M2) can reproduce it exactly.
 */
static int32_t buzz_waveform(int waveform, uint32_t phase, int odd_period) {
    int32_t p = (int32_t)(phase >> 16), r;
    switch (waveform) {
    case 0: {
        /* 3/4 triangle plus 1/4 saw tilted at 7/8, in units of 8192 */
        int32_t tri = 8192 - (abs(4 * p - 131072) >> 3);
        int32_t tilted = p < 57344 ? ((p * 18725) >> 16) - 8192 :
                                     2 * (65536 - p) - 8192;
        return (3 * tri + tilted) >> 2;
    }
    case 1: /* saw tilted at 0.975 */
        return phase < 0xf9999999u ? ((p * 16804) >> 16) - 8192 :
                                     10 * (65536 - p) - 8192;
    case 2: {
        /* 0.83 saw, less 0.085 on alternate half periods, times 0.653 */
        int32_t saw = (int16_t)p;
        int dip = odd_period ? phase < 0x80000000u : phase > 0x80000000u;
        return ((saw * 8880) >> 16) - (dip ? 909 : 0);
    }
    case 3: /* square at 0.4 */
        return phase < 0x66666666u ? 4096 : -4096;
    case 4: /* pulse at 0.255 */
        return phase < 0x4147ae14u ? 4096 : -4096;
    case 5:
        if (p < 32768) {
            r = 3 * 65536 - abs(24 * p - 6 * 65536);
            r = 2 * r + 3 * 65536;
            r = r > -122880 ? (int32_t)(((int64_t)r * 13107) >> 16) - 65536 :
                              r + 32768;
        } else {
            r = 65536 - abs(16 * p - 12 * 65536) + 32768;
        }
        return (int32_t)(((int64_t)r * 7282) >> 18);  /* / 36 */
    case 7: {
        /* second triangle at 109/110 of the pitch, whole periods behind */
        int32_t p2 = ((int32_t)divide_by_110((uint32_t)p * 109u) +
                      (odd_period ? 64940 : 0)) & 0xffff;
        r = 2 * 65536 - abs(8 * p - 4 * 65536);
        r += 65536 - abs(4 * p2 - 2 * 65536);
        r += 16384 - abs(((2 * p + 32768) & 0xffff) - 32768);
        r += 8192 - abs((((4 * p) & 0xffff) >> 1) - 16384);
        return (int32_t)(((int64_t)r * 2731) >> 16);  /* / 24 */
    }
    default:
        return basic_waveform(waveform, phase);
    }
}

static inline int32_t waveform_sample(p8p_audio_channel_t *channel, int32_t increment) {
    uint32_t phase = channel->phase;
    uint32_t next_phase = phase + (uint32_t)(increment > 0 ? increment : 0);
    channel->phase = next_phase;
    if (channel->waveform == 6) {
        channel->noise ^= channel->noise << 13;
        channel->noise ^= channel->noise >> 17;
        channel->noise ^= channel->noise << 5;
        return (int16_t)(channel->noise >> 16) >> 2;
    }
    return basic_waveform(channel->waveform, phase);
}

/* Detune adds a second oscillator at half level; ratios from Fake-08. */
static uint32_t detune_factor_q16(int waveform, int detune) {
    switch (waveform) {
    case 0: return detune == 1 ? 49152u : 98304u;      /* 3/4, 3/2 */
    case 5: return detune == 1 ? 65865u : 263467u;     /* 200/199, 800/199 */
    case 7: return detune == 1 ? 64225u : 131731u;     /* 49/50, 400/199 */
    default: return detune == 1 ? 65865u : 131731u;    /* 200/199, 400/199 */
    }
}

/*
 * PICO-8's noise is white noise through a one-pole low-pass that opens with
 * pitch, louder at low notes.  Formula from zepto8 via Fake-08 (WTFPL),
 * measured from PICO-8 exports; here in fixed point.
 */
static __attribute__((noinline)) void noise_gain(
    p8p_audio_extra_t *extra, const p8p_audio_channel_t *voice) {
    /* 1.5 * (1 + f^2) * 16384 with f = 1 - key / 63 */
    int32_t closed = 63 - voice->key;
    extra->noise_key = (uint8_t)(voice->key + 1);
    extra->noise_gain = 24576 + 24576 * closed * closed / 3969;
}

/* keep = 1 / (1 + scale), scale = increment * 8.858923 / 2^32, in Q16.  The
 * divide runs once per note, or once per sample while the pitch moves. */
static __attribute__((noinline)) void noise_filter(
    p8p_audio_extra_t *extra, int32_t increment) {
    uint64_t scaled = ((uint64_t)(uint32_t)(increment > 0 ? increment : 0) *
                       580582u) >> 16;
    extra->noise_increment = increment;
    extra->noise_keep = (uint32_t)((1ull << 48) / ((1ull << 32) + scaled));
}

static inline int32_t filtered_noise(p8p_audio_extra_t *extra,
                                     const p8p_audio_channel_t *voice,
                                     int32_t increment, int32_t white) {
    if (increment != extra->noise_increment)
        noise_filter(extra, increment);
    if (extra->noise_key != (uint8_t)(voice->key + 1))
        noise_gain(extra, voice);
    /* level = level * keep + white * (1 - keep) / 8192, level in Q24 */
    extra->noise_level = (int32_t)(((int64_t)extra->noise_level *
                                    extra->noise_keep) >> 16) +
                         ((white * (int32_t)(65536u - extra->noise_keep)) >> 5);
    return (int32_t)(((int64_t)extra->noise_level * extra->noise_gain) >> 24);
}

/* x / 3 truncated toward zero, exact for |x| < 2^30 (GCC keeps a hardware
 * divide for constants). */
static inline int32_t divide_by_3(int32_t x) {
    int32_t high = (int32_t)(((int64_t)x * 1431655766LL) >> 32);
    return high - (x >> 31);
}

/* The detune filter's second oscillator at half level.  Out of line: most
 * sounds have no filters, and the hot path stays small. */
static __attribute__((noinline)) int32_t detune_sample(
    p8p_audio_extra_t *extra, int waveform, uint8_t filters, int32_t increment) {
    /* (filters / 8) % 3 for filters 0-255, without a hardware remainder. */
    int detune = (int)(filters >> 3) - 3 * (int)(((filters >> 3) * 11u) >> 5);
    if (!detune)
        return 0;
    int second_wave = (detune == 2 && waveform == 5) ? 0 : waveform;
    uint32_t factor = detune_factor_q16(waveform, detune);
    uint32_t step = (uint32_t)(((uint64_t)(uint32_t)(increment > 0 ? increment : 0) *
                                factor) >> 16);
    int32_t sample = basic_waveform(second_wave, extra->detune_phase) / 2;
    extra->detune_phase += step;
    return sample;
}

/* One voice's sample including the buzz, noiz and detune filters. */
static inline __attribute__((always_inline)) int32_t voice_sample(
    p8p_audio_extra_t *extra, p8p_audio_channel_t *voice, int32_t increment,
    uint8_t filters) {
    uint32_t phase = voice->phase;
    int buzz = (filters & 4) != 0;
    int noiz = (filters & 2) != 0;
    int32_t sample;
    if (buzz && voice->waveform != 6) {
        uint32_t next_phase = phase + (uint32_t)(increment > 0 ? increment : 0);
        voice->phase = next_phase;
        sample = buzz_waveform(voice->waveform, phase, extra->odd_period);
        if (next_phase < phase)
            extra->odd_period ^= 1;
    } else if (voice->waveform == 7) {
        /* Twice one triangle, plus one running 109/110 as fast. */
        uint32_t step = (uint32_t)(increment > 0 ? increment : 0);
        voice->phase = phase + step;
        sample = divide_by_3(2 * triangle(phase) +
                             triangle(phase - extra->phaser_lag));
        extra->phaser_lag += divide_by_110(step);
    } else {
        sample = waveform_sample(voice, increment);
        if (voice->waveform == 6)
            sample = filtered_noise(extra, voice, increment, sample);
        if (noiz && voice->waveform == 6) {
            /* Sounds a bit like a saw tooth: scale by 2*(t or t-1). */
            int32_t saw = (int32_t)(phase >> 16);
            if (saw >= 32768) saw -= 65536;
            sample = (int32_t)(((int64_t)sample * saw) >> 15);
        }
    }
    if (filters >= 8 && voice->waveform != 6)
        sample += detune_sample(extra, voice->waveform, filters, increment);
    return sample;
}

/* The fade-out of a sound that has ended runs for only 70 samples, so it
 * calls an out-of-line copy and keeps the hot paths inlined. */
static __attribute__((noinline)) int32_t tail_voice_sample(
    p8p_audio_extra_t *extra, p8p_audio_channel_t *voice, int32_t increment,
    uint8_t filters) {
    return voice_sample(extra, voice, increment, filters);
}

/* Instantaneous pitch step of a voice, applying vibrato and arpeggios. */
static inline int32_t voice_increment(p8p_audio_t *audio, p8p_audio_channel_t *voice) {
    int32_t increment = voice->increment;
    if (voice->effect == 2) {
        int32_t lfo = triangle(voice->vibrato_phase);
        voice->vibrato_phase += 1342177u; /* 7.5 Hz */
        increment += (int32_t)(((int64_t)increment * lfo) >> 19);
    } else if (voice->effect == 6 || voice->effect == 7) {
        uint8_t *sfx = sfx_data(audio, voice->sfx);
        int rate = (sfx[65] <= 8 ? 2 : 1) * (voice->effect == 6 ? 30 : 15);
        int arp = (int)(voice->sample_in_note /
                        (P8P_SYNTH_RATE / (unsigned)rate)) & 3;
        int note = (voice->note & ~3) | arp;
        uint8_t key = sfx[note * 2] & 0x3f;
        increment = NOTE_INCREMENT(key);
    }
    return increment;
}

static inline void voice_step(p8p_audio_t *audio, p8p_audio_channel_t *voice) {
    voice->increment += voice->increment_step;
    voice->volume_q16 += voice->volume_step;
    if (++voice->sample_in_note >= voice->note_samples)
        advance_note(audio, voice);
}

/*
 * Custom instruments: a note whose custom bit is set plays SFX 0-7 at the
 * instrument's own speed, loops and effects, transposed by the note's pitch
 * relative to C-2.  As in Fake-08 it restarts when the parent's instrument or
 * key changes, when the parent loops or relaunches, or when the instrument
 * has finished.
 */
static void parent_note_started(p8p_audio_t *audio, int index) {
    p8p_audio_channel_t *channel = &audio->channels[index];
    p8p_audio_extra_t *extra = &audio->extra[index];
    uint8_t *sfx = sfx_data(audio, channel->sfx);
    int custom = (sfx[channel->note * 2 + 1] & 0x80) != 0;
    int restart = channel->waveform != extra->last_instrument ||
                  channel->key != extra->last_key ||
                  channel->sfx != extra->seen_sfx ||
                  channel->note <= extra->seen_note ||
                  extra->instrument.sfx < 0;
    extra->last_instrument = channel->waveform;
    extra->last_key = channel->key;
    extra->seen_sfx = channel->sfx;
    extra->seen_note = channel->note;
    extra->parent_custom = (uint8_t)(custom && channel->volume > 0);
    if (extra->parent_custom && restart) {
        p8p_audio_channel_t *voice = &extra->instrument;
        memset(voice, 0, sizeof(*voice));
        voice->sfx = channel->waveform;
        voice->end_note = 32;
        voice->can_loop = 1;
        voice->previous_key = 24;
        voice->noise = 0x6a09e667u ^ (uint32_t)(index * 0x10203u);
        configure_note(audio, voice);
    }
}

/* Dampen filters: RBJ high shelves at 2400 Hz/-6 dB and 1000 Hz/-12 dB
 * for 24 kHz, coefficients b0 b1 b2 a1 a2 in Q28 (computed in double). */
static const int32_t damp_coefficients[2][5] = {
    {156068229, -156666598, 55513623, -339918501, 126398300},
    {76714769, -114154072, 45617632, -466645639, 206388510},
};

/* State keeps 8 fraction bits: rounding the feedback to whole samples would
 * add audible noise near these filters' poles. */
static int32_t run_biquad(p8p_biquad_t *state, const int32_t *c, int32_t input) {
    int32_t x = input * 256;
    int64_t sum = (int64_t)c[0] * x + (int64_t)c[1] * state->x1 +
                  (int64_t)c[2] * state->x2 - (int64_t)c[3] * state->y1 -
                  (int64_t)c[4] * state->y2;
    int32_t y = (int32_t)(sum >> 28);
    state->x2 = state->x1;
    state->x1 = x;
    state->y2 = state->y1;
    state->y1 = y;
    return y >> 8;
}

/* Reverb and dampen for one channel's contribution to the mix. */
static int32_t channel_effects(p8p_audio_t *audio, int index, int32_t value,
                               uint8_t filters) {
    p8p_audio_extra_t *extra = &audio->extra[index];
    int reverb = (filters / 24) % 3;
    int dampen = (filters / 72) % 3;
    uint8_t hw_reverb = audio->hw[1];
    uint8_t hw_lowpass = audio->hw[3];
    int reverb_short = reverb == 1 || (hw_reverb & (1u << (index + 4)));
    int reverb_long = reverb == 2 || (hw_reverb & (1u << index));
    int damp1 = dampen == 1 || (hw_lowpass & (1u << (index + 4)));
    int damp2 = dampen == 2 || (hw_lowpass & (1u << index));
    uint32_t short_slot = extra->reverb_short_slot;
    uint32_t long_slot = extra->reverb_long_slot;
    if (reverb_short)
        value += extra->reverb_short[short_slot] / 2;
    if (reverb_long)
        value += extra->reverb_long[long_slot] / 2;
    int32_t stored = value > 32767 ? 32767 : value < -32768 ? -32768 : value;
    extra->reverb_short[short_slot] = (int16_t)stored;
    extra->reverb_long[long_slot] = (int16_t)stored;
    /* Wrapping counters: a % per line was two hardware divides per channel
     * per sample. */
    extra->reverb_short_slot = (uint16_t)(short_slot + 1 == P8P_REVERB_SHORT ?
                                          0 : short_slot + 1);
    extra->reverb_long_slot = (uint16_t)(long_slot + 1 == P8P_REVERB_LONG ?
                                         0 : long_slot + 1);
    if (damp1)
        value = run_biquad(&extra->damp1, damp_coefficients[0], value);
    if (damp2)
        value = run_biquad(&extra->damp2, damp_coefficients[1], value);
    return value;
}

static void reset_extra(p8p_audio_t *audio) {
    memset(audio->extra, 0, sizeof(audio->extra));
    audio->pcm_read = audio->pcm_count = audio->pcm_phase = 0;
    audio->held_sample = 0;
    audio->second_output = 0;
    for (int channel = 0; channel < P8P_AUDIO_CHANNELS; ++channel) {
        audio->extra[channel].instrument.sfx = -1;
        audio->extra[channel].seen_sfx = -1;
        audio->extra[channel].seen_note = -1;
        audio->extra[channel].last_instrument = 0xff;
        audio->extra[channel].last_key = 0xff;
        audio->extra[channel].noise_increment = INT32_MIN;  /* no filter yet */
    }
}

p8p_audio_t *p8p_audio_create(uint8_t *ram) {
    p8p_audio_t *audio = (p8p_audio_t *)calloc(1, sizeof(*audio));
    if (audio)
        p8p_audio_reset(audio, ram);
    return audio;
}

void p8p_audio_destroy(p8p_audio_t *audio) {
    free(audio);
}

void p8p_audio_reset(p8p_audio_t *audio, uint8_t *ram) {
    if (!audio)
        return;
    memset(audio, 0, sizeof(*audio));
    audio->ram = ram;
    audio->hw = ram + 0x5f40;
    audio->music_pattern = -1;
    audio->music_count = -1;
    audio->music_volume_q24 = 1 << 24;
    for (int channel = 0; channel < 4; ++channel)
        audio->channels[channel].sfx = -1;
    reset_extra(audio);
}

int p8p_audio_sfx(p8p_audio_t *audio, int sfx, int channel,
                  int offset, int length) {
    if (!audio || sfx < -2 || sfx > 63 || channel < -2 || channel > 3 ||
        offset > 31)
        return -1;
    if (channel == -2) {
        for (int i = 0; i < 4; ++i)
            if (audio->channels[i].sfx == sfx)
                stop_channel(&audio->channels[i]);
        return -1;
    }
    if (sfx == -1 || sfx == -2) {
        for (int i = 0; i < 4; ++i) {
            if (channel >= 0 && i != channel)
                continue;
            if (!audio->channels[i].is_music) {
                if (sfx == -1) stop_channel(&audio->channels[i]);
                else audio->channels[i].can_loop = 0;
            }
        }
        return -1;
    }
    if (channel < 0) {
        for (int i = 0; i < 4; ++i)
            if (!(audio->music_mask & (1u << i)) &&
                (audio->channels[i].sfx < 0 || audio->channels[i].sfx == sfx)) {
                channel = i;
                break;
            }
    }
    if (channel < 0)
        for (int i = 0; i < 4; ++i)
            if (!(audio->music_mask & (1u << i))) {
                channel = i;
                break;
            }
    if (channel < 0)
        return -1;
    for (int i = 0; i < 4; ++i)
        if (i != channel && audio->channels[i].sfx == sfx)
            stop_channel(&audio->channels[i]);
    launch_sfx(audio, sfx, channel, offset < 0 ? 0 : offset, length, 0);
    return channel;
}

void p8p_audio_music(p8p_audio_t *audio, int pattern, int fade_ms, int mask) {
    if (!audio || pattern < -1 || pattern > 63)
        return;
    audio->music_mask = (uint8_t)(mask & 15);
    if (pattern < 0 && fade_ms > 0) {
        uint32_t samples = (uint32_t)fade_ms * (P8P_SYNTH_RATE / 1000u);
        audio->music_fade_step = -(audio->music_volume_q24 / (int32_t)samples);
        if (audio->music_fade_step == 0)
            audio->music_fade_step = -1;
        return;
    }
    if (pattern >= 0 && fade_ms > 0) {
        uint32_t samples = (uint32_t)fade_ms * (P8P_SYNTH_RATE / 1000u);
        audio->music_volume_q24 = 0;
        audio->music_fade_step = (1 << 24) / (int32_t)samples;
        if (audio->music_fade_step == 0)
            audio->music_fade_step = 1;
    } else {
        audio->music_fade_step = 0;
        audio->music_volume_q24 = pattern < 0 ? 0 : 1 << 24;
    }
    audio->music_count = pattern < 0 ? -1 : 0;
    start_music_pattern(audio, pattern);
}

int p8p_audio_channel_sfx(const p8p_audio_t *audio, int channel) {
    if (!audio || channel < 0 || channel >= P8P_AUDIO_CHANNELS)
        return -1;
    return audio->channels[channel].sfx;
}

int p8p_audio_channel_note(const p8p_audio_t *audio, int channel) {
    if (!audio || channel < 0 || channel >= P8P_AUDIO_CHANNELS ||
        audio->channels[channel].sfx < 0)
        return -1;
    return audio->channels[channel].note;
}

int p8p_audio_music_pattern(const p8p_audio_t *audio) {
    return audio ? audio->music_pattern : -1;
}

int p8p_audio_music_count(const p8p_audio_t *audio) {
    return audio ? audio->music_count : -1;
}

int p8p_audio_music_ticks(const p8p_audio_t *audio) {
    uint32_t total, played;
    if (!audio || !audio->ram || audio->music_pattern < 0)
        return -1;
    /* Ticks of 183/22050 s since the pattern started, as stat(26). */
    total = pattern_duration_samples((p8p_audio_t *)audio, audio->music_pattern);
    played = total > audio->music_samples_remaining ?
             total - audio->music_samples_remaining : 0;
    return (int)(((uint64_t)played * 22050u) / (183u * P8P_SYNTH_RATE));
}

/* One mono sample at P8P_SYNTH_RATE: all four channels plus PCM. */
/* Music position and fade, once per synthesized sample. */
static void advance_sequencer(p8p_audio_t *audio) {
    if (audio->music_pattern >= 0) {
        if (audio->music_samples_remaining == 0)
            advance_music(audio);
        if (audio->music_samples_remaining)
            --audio->music_samples_remaining;
    }
    if (audio->music_fade_step) {
        audio->music_volume_q24 += audio->music_fade_step;
        if (audio->music_volume_q24 <= 0) {
            audio->music_volume_q24 = 0;
            audio->music_fade_step = 0;
            start_music_pattern(audio, -1);
        } else if (audio->music_volume_q24 >= (1 << 24)) {
            audio->music_volume_q24 = 1 << 24;
            audio->music_fade_step = 0;
        }
    }
}

/*
 * PICO-8 moves a channel to each new volume in a straight line over 64 of
 * its 22050 Hz samples, about 2.9 ms, including the fall to silence when a
 * sound ends.  Without it a note that starts away from its waveform's zero
 * jumps there in one sample, which low notes make audible as a click.
 */
#define P8P_VOLUME_RAMP_SAMPLES 70

static void start_volume_ramp(p8p_audio_extra_t *extra, int32_t target) {
    extra->ramp_offset = extra->applied_volume - target;
    extra->ramp_step = extra->ramp_offset / P8P_VOLUME_RAMP_SAMPLES;
    extra->ramp_left = extra->ramp_offset ? P8P_VOLUME_RAMP_SAMPLES : 0;
}

static inline int32_t ramped_volume(p8p_audio_extra_t *extra, int32_t target) {
    int32_t volume = target;
    if (extra->ramp_left) {
        volume += extra->ramp_offset;
        extra->ramp_offset -= extra->ramp_step;
        if (--extra->ramp_left) {
            extra->applied_volume = volume;
            return volume;
        }
        /* The step is truncated, so the last sample can sit a little off
         * target.  Count the ramp as arrived: otherwise a fade to silence
         * restarts from that remainder forever and the channel never stops
         * synthesizing. */
        extra->ramp_offset = 0;
    }
    extra->applied_volume = target;
    return volume;
}

/* x / 70 truncated toward zero, exact for |x| < 2^25 (a crossfade term is
 * at most 69 times twice a channel's output). */
static inline int32_t divide_by_70(int32_t x) {
    int32_t high = (int32_t)(((int64_t)x * 61356676LL) >> 32);
    return high - (x >> 31);
}

/* A note that changes waveform can begin away from where the last one ended,
 * so it crossfades from the last output over the same 2.9 ms.  The same
 * waveform carries on from its phase, and its own edges stay sharp; volume
 * changes are already continuous through the ramp above. */
static inline int32_t joined_value(p8p_audio_extra_t *extra, int32_t value,
                                   int waveform_changed) {
    if (waveform_changed) {
        extra->joint_from = extra->last_value;
        extra->joint_left = P8P_VOLUME_RAMP_SAMPLES;
    }
    if (extra->joint_left) {
        int32_t left = (int32_t)--extra->joint_left;
        value += divide_by_70((extra->joint_from - value) * left);
    }
    extra->last_value = value;
    return value;
}

/* x / 56 truncated toward zero, exact for every int32 x.  GCC keeps a
 * hardware divide for the constant, which the os20 CPU's radix-2 divider
 * runs for every active channel of every synthesized sample. */
static inline int32_t divide_by_56(int32_t x) {
    int32_t high = (int32_t)(((int64_t)x * -1840700269LL) >> 32);
    return ((high + x) >> 5) - (x >> 31);
}

static int32_t synthesize(p8p_audio_t *audio) {
    int32_t mix = 0;
    advance_sequencer(audio);
    /* Reverb and distortion apply to every channel; read them once. */
    int hw_effects = audio->hw[1] | audio->hw[3];
    for (int index = 0; index < 4; ++index) {
        p8p_audio_channel_t *channel = &audio->channels[index];
        p8p_audio_extra_t *extra = &audio->extra[index];
        int32_t increment;
        int32_t sample;
        int32_t volume;
        uint8_t filters;
        int note_started;
        if (channel->sfx < 0) {
            /* Idle: nothing to fade.  One test, as idle is the common case. */
            if (!(extra->applied_volume | (int32_t)extra->ramp_left |
                  extra->effects_left))
                continue;
            if (!(extra->applied_volume | (int32_t)extra->ramp_left)) {
                /* Faded out, but reverb or dampen still sound: run them on
                 * silence until a whole long delay line has come out 0. */
                int32_t value = channel_effects(audio, index, 0,
                                                extra->tail_filters);
                if (value)
                    extra->effects_left = P8P_REVERB_LONG;
                else
                    --extra->effects_left;
                mix += value;
                continue;
            }
            /* A sound that just ended fades out on its last waveform. */
            if (!extra->ramp_left)
                start_volume_ramp(extra, 0);
            if (extra->parent_custom && extra->instrument.sfx >= 0) {
                p8p_audio_channel_t *voice = &extra->instrument;
                int32_t scaled = (int32_t)(((int64_t)voice->increment *
                                            extra->factor_q16) >> 16);
                sample = tail_voice_sample(extra, voice, scaled,
                                           extra->tail_filters);
            } else {
                sample = tail_voice_sample(extra, channel, channel->increment,
                                           extra->tail_filters);
            }
            volume = ramped_volume(extra, 0);
            int32_t value = joined_value(
                extra, divide_by_56(sample * ((volume + 4096) >> 13)), 0);
            /* Only this channel's own hardware bits keep its tail alive. */
            int effects = extra->tail_filters >= 24 ||
                          (hw_effects & (0x11 << index));
            if (!extra->ramp_left) {
                /* Faded out: the next sound starts from silence. */
                extra->last_value = 0;
                extra->joint_left = 0;
                extra->effects_left = effects ? P8P_REVERB_LONG : 0;
            }
            if (effects)
                value = channel_effects(audio, index, value, extra->tail_filters);
            mix += value;
            continue;
        }
        note_started = channel->sample_in_note == 0;
        if (note_started)
            parent_note_started(audio, index);
        increment = voice_increment(audio, channel);
        if (extra->parent_custom) {
            p8p_audio_channel_t *voice = &extra->instrument;
            if (voice->sfx >= 0) {
                note_started |= voice->sample_in_note == 0;
                /* Transpose by the parent pitch relative to C-2:
                 * 2^40 / note_increment[24] = 46969 (Q24 reciprocal),
                 * one more shift for the doubled NOTE_INCREMENT. */
                if (increment != extra->factor_increment) {
                    extra->factor_increment = increment;
                    extra->factor_q16 = (uint32_t)(
                        ((uint64_t)(uint32_t)(increment > 0 ? increment : 0) *
                         46969u) >> 25);
                }
                int32_t voice_inc = voice_increment(audio, voice);
                int32_t scaled = (int32_t)(((int64_t)voice_inc *
                                            extra->factor_q16) >> 16);
                filters = sfx_data(audio, voice->sfx)[64];
                sample = voice_sample(extra, voice, scaled, filters);
                /* q16 x q16 / 7 without a division: both volumes are
                 * at most 7 << 16, so the >> 8 product fits 32 bits;
                 * 9363/65536 ~ 1/7. */
                uint32_t product = (uint32_t)(voice->volume_q16 >> 8) *
                                   (uint32_t)(channel->volume_q16 >> 8);
                volume = (int32_t)(((uint64_t)product * 9363u) >> 16);
                voice_step(audio, voice);
            } else {
                filters = 0;  /* instrument finished: silent */
                sample = 0;
                volume = 0;
                extra->last_waveform = channel->waveform;
            }
        } else {
            filters = sfx_data(audio, channel->sfx)[64];
            sample = voice_sample(extra, channel, increment, filters);
            volume = channel->volume_q16;
        }
        if (channel->is_music)
            volume = (volume >> 8) * (audio->music_volume_q24 >> 16);
        if (note_started)
            start_volume_ramp(extra, volume);
        volume = ramped_volume(extra, volume);
        extra->tail_filters = filters;
        /* The waveform only changes when a note (or an instrument note)
         * starts, or when an instrument ends (set above), so it is only
         * compared and recorded then. */
        int waveform_changed = 0;
        if (note_started) {
            uint8_t waveform = extra->parent_custom && extra->instrument.sfx >= 0 ?
                (uint8_t)(extra->instrument.waveform | 8) : channel->waveform;
            waveform_changed = waveform != extra->last_waveform;
            extra->last_waveform = waveform;
        }
        int32_t value = joined_value(
            extra, divide_by_56(sample * ((volume + 4096) >> 13)),
            waveform_changed);
        if (filters >= 24 || hw_effects) {
            value = channel_effects(audio, index, value, filters);
            /* Echoes outlive the note even when it stops at zero volume
             * (no fade-out ramp then), so drain them once it ends. */
            if (filters >= 24 || (hw_effects & (0x11 << index)))
                extra->effects_left = P8P_REVERB_LONG;
        }
        mix += value;
        voice_step(audio, channel);
    }
    mix = (mix * P8P_VOICE_GAIN_Q5) >> 5;
    if (audio->pcm_count) {
        /* 8-bit unsigned PCM, held for each 5512.5 Hz sample period. */
        mix += ((int32_t)audio->pcm[audio->pcm_read] - 128) * 256;
        uint32_t next_phase = audio->pcm_phase + P8P_PCM_STEP;
        if (next_phase < audio->pcm_phase) {
            audio->pcm_read = (audio->pcm_read + 1) % P8P_PCM_CAPACITY;
            --audio->pcm_count;
        }
        audio->pcm_phase = next_phase;
    }
    if (mix > 32767) mix = 32767;
    if (mix < -32768) mix = -32768;
    return mix;
}

/*
 * Mute: advance everything with timing -- music position and fades, notes
 * with their slides and volume envelopes, custom instruments and the PCM
 * stream -- exactly as synthesize() does, but make no sound.  Oscillator
 * and noise phases, vibrato, reverb and filters only shape the waveform and
 * are left alone.
 */
static void silent_sample(p8p_audio_t *audio) {
    advance_sequencer(audio);
    for (int index = 0; index < 4; ++index) {
        p8p_audio_channel_t *channel = &audio->channels[index];
        p8p_audio_extra_t *extra = &audio->extra[index];
        if (channel->sfx < 0)
            continue;
        if (channel->sample_in_note == 0)
            parent_note_started(audio, index);
        if (extra->parent_custom && extra->instrument.sfx >= 0)
            voice_step(audio, &extra->instrument);
        voice_step(audio, channel);
    }
    if (audio->pcm_count) {
        uint32_t next_phase = audio->pcm_phase + P8P_PCM_STEP;
        if (next_phase < audio->pcm_phase) {
            audio->pcm_read = (audio->pcm_read + 1) % P8P_PCM_CAPACITY;
            --audio->pcm_count;
        }
        audio->pcm_phase = next_phase;
    }
}

/* count samples of voice_step() that cannot end the note. */
static void bulk_step(p8p_audio_channel_t *voice, uint32_t count) {
    voice->increment = (int32_t)((uint32_t)voice->increment +
                                 (uint32_t)voice->increment_step * count);
    voice->volume_q16 = (int32_t)((uint32_t)voice->volume_q16 +
                                  (uint32_t)voice->volume_step * count);
    voice->sample_in_note += count;
}

/* Samples of a voice that can be bulk-stepped (0: step it singly). */
static uint32_t bulk_room(const p8p_audio_channel_t *voice) {
    if (voice->sample_in_note == 0 ||
        voice->sample_in_note + 1 >= voice->note_samples)
        return 0;
    return voice->note_samples - voice->sample_in_note - 1;
}

/* silent_sample() samples times, in one step wherever no note, pattern,
 * fade or PCM boundary falls in between. */
static void advance_silently(p8p_audio_t *audio, uint32_t samples) {
    while (samples) {
        uint32_t chunk = samples;
        if (audio->music_fade_step)
            chunk = 0;
        if (audio->music_pattern >= 0 &&
            audio->music_samples_remaining < chunk)
            chunk = audio->music_samples_remaining;
        for (int index = 0; index < 4 && chunk; ++index) {
            const p8p_audio_channel_t *channel = &audio->channels[index];
            const p8p_audio_extra_t *extra = &audio->extra[index];
            uint32_t room;
            if (channel->sfx < 0)
                continue;
            room = bulk_room(channel);
            if (room < chunk) chunk = room;
            if (extra->parent_custom && extra->instrument.sfx >= 0) {
                room = bulk_room(&extra->instrument);
                if (room < chunk) chunk = room;
            }
        }
        if (audio->pcm_count && chunk) {
            /* Stop short of the sample whose phase wraps. */
            uint64_t to_wrap = ((1ull << 32) - audio->pcm_phase +
                                P8P_PCM_STEP - 1) / P8P_PCM_STEP;
            if (to_wrap - 1 < chunk)
                chunk = (uint32_t)(to_wrap - 1);
        }
        if (!chunk) {
            silent_sample(audio);
            --samples;
            continue;
        }
        if (audio->music_pattern >= 0)
            audio->music_samples_remaining -= chunk;
        for (int index = 0; index < 4; ++index) {
            p8p_audio_channel_t *channel = &audio->channels[index];
            p8p_audio_extra_t *extra = &audio->extra[index];
            if (channel->sfx < 0)
                continue;
            if (extra->parent_custom && extra->instrument.sfx >= 0)
                bulk_step(&extra->instrument, chunk);
            bulk_step(channel, chunk);
        }
        if (audio->pcm_count)
            audio->pcm_phase += P8P_PCM_STEP * chunk;
        samples -= chunk;
    }
}

void p8p_audio_skip(p8p_audio_t *audio, size_t frames) {
    size_t samples;
    if (!audio || !audio->ram)
        return;
    /* Output frames come in pairs per synthesized sample (render()). */
    samples = (frames + (audio->second_output ? 0u : 1u)) / 2u;
    if (frames & 1u)
        audio->second_output ^= 1;
    audio->held_sample = 0;
    /* Nothing is heard while skipping, so no ramp is left to finish. */
    for (int channel = 0; channel < P8P_AUDIO_CHANNELS; ++channel) {
        audio->extra[channel].applied_volume = 0;
        audio->extra[channel].ramp_left = 0;
        audio->extra[channel].ramp_offset = 0;
        audio->extra[channel].last_value = 0;
        audio->extra[channel].joint_left = 0;
        audio->extra[channel].effects_left = 0;
        memset(audio->extra[channel].reverb_short, 0,
               sizeof(audio->extra[channel].reverb_short));
        memset(audio->extra[channel].reverb_long, 0,
               sizeof(audio->extra[channel].reverb_long));
    }
    while (samples) {
        uint32_t part = samples > 0x40000000u ? 0x40000000u : (uint32_t)samples;
        advance_silently(audio, part);
        samples -= part;
    }
}

void p8p_audio_render(p8p_audio_t *audio, int16_t *stereo, size_t frames) {
    if (!stereo)
        return;
    if (!audio || !audio->ram) {
        memset(stereo, 0, frames * 2 * sizeof(*stereo));
        return;
    }

    if (frames && audio->second_output) {
        stereo[0] = stereo[1] = (int16_t)audio->held_sample;
        stereo += 2;
        --frames;
        audio->second_output = 0;
    }

    /* Each synthesis step supplies a midpoint followed by the held sample. */
    int32_t previous = audio->held_sample;
    for (; frames; frames -= 2, stereo += 4) {
        int32_t sample = synthesize(audio);
        int16_t midpoint = (int16_t)((previous + sample) / 2);
        stereo[0] = stereo[1] = midpoint;
        previous = sample;
        if (frames == 1) {
            audio->second_output = 1;
            break;
        }
        stereo[2] = stereo[3] = (int16_t)sample;
    }
    audio->held_sample = previous;
}

/* Layout of struct p8p_audio in 0.0.32, whose tail state files contain. */
typedef struct p8p_audio_v032 {
    uint8_t *ram;
    p8p_audio_channel_t channels[P8P_AUDIO_CHANNELS];
    int music_pattern;
    int music_count;
    uint8_t music_mask;
    uint32_t music_samples_remaining;
    int32_t music_volume_q24;
    int32_t music_fade_step;
} p8p_audio_v032_t;

#define P8P_AUDIO_V032_STATE_SIZE \
    (sizeof(p8p_audio_v032_t) - offsetof(p8p_audio_v032_t, channels))

P8P_STATIC_ASSERT(offsetof(p8p_audio_t, extra) - offsetof(p8p_audio_t, channels) >=
               P8P_AUDIO_V032_STATE_SIZE,
               "saved audio state must not overlap the unsaved extra state");

void p8p_audio_set_hw_registers(p8p_audio_t *audio, const uint8_t *registers) {
    if (audio && registers)
        audio->hw = registers;
}

int p8p_audio_pcm_push(p8p_audio_t *audio, const uint8_t *samples, int count) {
    int queued = 0;
    if (!audio || !samples)
        return 0;
    while (queued < count && audio->pcm_count < P8P_PCM_CAPACITY) {
        uint32_t slot = (audio->pcm_read + audio->pcm_count) % P8P_PCM_CAPACITY;
        audio->pcm[slot] = samples[queued++];
        ++audio->pcm_count;
    }
    return queued;
}

int p8p_audio_pcm_queued(const p8p_audio_t *audio) {
    return audio ? (int)audio->pcm_count : 0;
}

size_t p8p_audio_state_size(void) {
    /* The channels and music state, exactly as 0.0.32 saved them. */
    return P8P_AUDIO_V032_STATE_SIZE;
}

/*
 * Saved states keep 0.0.32's 48 kHz units, so files stay interchangeable
 * with builds that synthesized at the output rate: sample counts are twice
 * the synthesis-rate values, per-sample steps half (pitch steps a quarter,
 * as the pitch itself is halved).
 */
static void state_to_saved_units(p8p_audio_v032_t *state) {
    for (int i = 0; i < P8P_AUDIO_CHANNELS; ++i) {
        p8p_audio_channel_t *c = &state->channels[i];
        c->note_samples *= 2;
        c->sample_in_note *= 2;
        c->increment /= 2;
        c->increment_step /= 4;
        c->volume_step /= 2;
    }
    state->music_samples_remaining *= 2;
    state->music_fade_step /= 2;
}

static void state_from_saved_units(p8p_audio_v032_t *state) {
    for (int i = 0; i < P8P_AUDIO_CHANNELS; ++i) {
        p8p_audio_channel_t *c = &state->channels[i];
        c->note_samples = (c->note_samples + 1) / 2;
        c->sample_in_note /= 2;
        c->increment *= 2;
        c->increment_step *= 4;
        c->volume_step *= 2;
    }
    state->music_samples_remaining = (state->music_samples_remaining + 1) / 2;
    state->music_fade_step *= 2;
}

int p8p_audio_save_state(const p8p_audio_t *audio, void *destination,
                         size_t size) {
    size_t expected = p8p_audio_state_size();
    p8p_audio_v032_t state;
    if (!audio || !destination || size != expected)
        return -1;
    memcpy(&state.channels, &audio->channels, expected);
    state_to_saved_units(&state);
    memcpy(destination, &state.channels, expected);
    return 0;
}

int p8p_audio_load_state(p8p_audio_t *audio, uint8_t *ram,
                         const void *source, size_t size) {
    size_t expected = p8p_audio_state_size();
    if (!audio || !ram || !source || size != expected)
        return -1;
    p8p_audio_v032_t state;
    memcpy(&state.channels, source, expected);
    state_from_saved_units(&state);
    memcpy(&audio->channels, &state.channels, expected);
    audio->ram = ram;
    audio->hw = ram + 0x5f40;
    reset_extra(audio);
    return 0;
}
