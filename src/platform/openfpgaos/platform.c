#include "p8p/platform.h"
#include "p8p/display.h"
#include "p8p/runtime.h"
#include "p8p/audio_coproc.h"
#include "p8p/audio_coproc_driver.h"

#include "of.h"
#include "of_cache.h"
/* Save states need a runtime built from our openfpgaOS fork; the Diablo
 * runtime's SDK has no of_savestate.h and keeps the no-op fallbacks. */
#if defined(__has_include)
#if __has_include("of_savestate.h")
#include "of_savestate.h"
#define P8P_HAVE_OF_SAVESTATE 1
#endif
#endif

#include <stdint.h>
#include <string.h>
#include <unistd.h>

#define P8P_SAFE_VIDEO_WIDTH 320
#define P8P_SAFE_VIDEO_HEIGHT 288
/* Runtimes with a 1:1 128x128 scaler slot let the Pocket integer-scale the
 * PICO-8 screen to 11x (1408x1408) instead of our 2x into 320x288 (10x). */
#define P8P_NATIVE_VIDEO_WIDTH P8P_SCREEN_WIDTH
#define P8P_NATIVE_VIDEO_HEIGHT P8P_SCREEN_HEIGHT

static uint8_t logical_framebuffer[P8P_SCREEN_WIDTH * P8P_SCREEN_HEIGHT];
static of_video_mode_t active_mode;
static int audio_ring_capacity;
static int16_t audio_buffer[1024 * 2];
static unsigned requested_scale;
static int native_video;
static int native_video_unavailable;
static unsigned audio_volume = 100;
static int audio_paused;
static int audio_gain_q15 = 32768;

/* The PICO-8 bitstream's audio coprocessor (openfpgaCore p8audio) answers
 * at 0x4B000000; other bitstreams read 0 there, so the ID check fails and
 * sound stays on the CPU. */
#define P8P_COPROC_BASE 0x4B000000u
const uint8_t *p8p_coproc_firmware_data(size_t *size);
static p8p_coproc_t *audio_coproc;
static int coproc_gain_sent = -1;

static uint32_t coproc_read(void *context, uint32_t offset) {
    (void)context;
    return *(volatile uint32_t *)(uintptr_t)(P8P_COPROC_BASE + offset);
}

static void coproc_write(void *context, uint32_t offset, uint32_t value) {
    (void)context;
    *(volatile uint32_t *)(uintptr_t)(P8P_COPROC_BASE + offset) = value;
}

static void open_audio_coproc(void) {
#ifdef P8P_NO_COPROC
    return;  /* test builds: keep sound on the CPU */
#endif
    static const p8p_coproc_bus_t bus = {coproc_read, coproc_write, NULL};
    size_t size;
    const uint8_t *firmware = p8p_coproc_firmware_data(&size);
    audio_coproc = p8p_coproc_open(&bus, firmware, size);
    p8p_runtime_set_audio_coproc(audio_coproc);
}

/* Volume and the menu's pause, as the coprocessor's output gain.  The CPU
 * path fades pause in and out; here it switches at once. */
static void update_coproc_gain(void) {
    int gain = audio_paused ? 0 : (int)(32768u * audio_volume / 100u);
    if (gain != coproc_gain_sent) {
        p8p_coproc_set_gain(audio_coproc, gain);
        coproc_gain_sent = gain;
    }
}

static const uint32_t pico8_palette[32] = {
    0x000000, 0x1d2b53, 0x7e2553, 0x008751,
    0xab5236, 0x5f574f, 0xc2c3c7, 0xfff1e8,
    0xff004d, 0xffa300, 0xffec27, 0x00e436,
    0x29adff, 0x83769c, 0xff77a8, 0xffccaa,
    0x291814, 0x111d35, 0x422136, 0x125359,
    0x742f29, 0x49333b, 0xa28879, 0xf3ef7d,
    0xbe1250, 0xff6c24, 0xa8e72e, 0x00b543,
    0x065ab5, 0x754665, 0xff6e59, 0xff9d81
};

static uint32_t dim_rgb_15(uint32_t color) {
    uint32_t red = (((color >> 16) & 0xffu) * 15u + 50u) / 100u;
    uint32_t green = (((color >> 8) & 0xffu) * 15u + 50u) / 100u;
    uint32_t blue = ((color & 0xffu) * 15u + 50u) / 100u;
    return (red << 16) | (green << 8) | blue;
}

static void install_palette(void) {
    of_video_palette_bulk(pico8_palette, 16);
    for (int i = 0; i < 16; ++i) {
        uint32_t dimmed = dim_rgb_15(pico8_palette[i]);
        uint32_t extended_dimmed = dim_rgb_15(pico8_palette[16 + i]);

        of_video_palette((uint8_t)(16 + i), dimmed);
        of_video_palette((uint8_t)(32 + i), extended_dimmed);
        of_video_palette((uint8_t)(128 + i), pico8_palette[16 + i]);
    }
}

static int set_video_geometry(uint16_t width, uint16_t height) {
    of_video_mode_t requested;
    of_video_mode_t normalized;

    memset(&requested, 0, sizeof(requested));
    requested.width = width;
    requested.height = height;
    requested.stride = width;
    requested.color_mode = OF_VIDEO_MODE_8BIT;
    if (of_video_check_mode(&requested, &normalized) != 0 ||
        normalized.width != width ||
        normalized.height != height ||
        normalized.color_mode != OF_VIDEO_MODE_8BIT ||
        of_video_set_mode(&normalized) != 0)
        return -1;

    of_video_get_mode(&active_mode);
    if (active_mode.width != width ||
        active_mode.height != height ||
        active_mode.color_mode != OF_VIDEO_MODE_8BIT)
        return -1;
    install_palette();
    return 0;
}

static int set_video_mode(void) {
    /* Clear the flag only once 320x288 is really active: a failed switch
     * leaves the previous (possibly 128x128) mode in place. */
    int result = set_video_geometry(P8P_SAFE_VIDEO_WIDTH, P8P_SAFE_VIDEO_HEIGHT);
    if (result == 0)
        native_video = 0;
    return result;
}

/* Try the 128x128 scaler slot.  Any size without a slot of its own falls
 * back to slot 0 and is stretched (the cropped image seen on hardware), so
 * keep it only when the runtime reports a matching physical scanout. */
static int set_native_video_mode(void) {
    of_video_caps_t caps;

    if (set_video_geometry(P8P_NATIVE_VIDEO_WIDTH, P8P_NATIVE_VIDEO_HEIGHT) != 0)
        goto unavailable;
    memset(&caps, 0, sizeof(caps));
    of_video_get_caps(&caps);
    if (caps.physical_width != P8P_NATIVE_VIDEO_WIDTH ||
        caps.physical_height != P8P_NATIVE_VIDEO_HEIGHT)
        goto unavailable;
    native_video = 1;
    return 0;

unavailable:
    if (set_video_mode() != 0)
        return -2; /* still not 320x288: let a later scale change retry */
    /* Do not probe again on every settings save. */
    native_video_unavailable = 1;
    return -1;
}

/* Declare our scaler slots (must match dist/core/video.json).  Runtimes
 * with a writable slot table then emit a real 128x128 raster for slot 6;
 * older ones return -1 and keep their fixed table, which is fine because
 * set_native_video_mode() only keeps 128x128 when caps report it. */
static void declare_scaler_slots(void) {
#ifdef OF_VIDEO_SCALER_SLOT_T_DEFINED
    /* The table below and dist/core/video.json both list exactly 8 slots. */
    _Static_assert(OF_VIDEO_SCALER_SLOTS == 8,
                   "scaler slot table must match dist/core/video.json");
    static const of_video_scaler_slot_t slots[OF_VIDEO_SCALER_SLOTS] = {
        {320, 240}, {320, 200}, {320, 224}, {320, 256},
        {320, 288}, {400, 300},
        {P8P_NATIVE_VIDEO_WIDTH, P8P_NATIVE_VIDEO_HEIGHT},
        {640, 480},
    };
    (void)of_video_set_scaler_slots(slots, OF_VIDEO_SCALER_SLOTS);
#endif
}

/* Native code (src/runtime/vm_native.cpp) was just written through the
 * D-cache: write it back and drop stale I-cache lines before it runs. */
void p8p_platform_code_written(void *code, size_t size) {
    (void)code;
    (void)size;
    of_cache_flush();
}

int p8p_platform_init(void) {
    of_video_init();
    declare_scaler_slots();
    /*
     * The current openfpgaOS Pocket bitstream has a proven 320x288 scanout
     * path.  Requesting 128x128 changes the software framebuffer geometry,
     * but does not produce a matching APF scanout timing on hardware; Pocket
     * then magnifies only part of the image.  Scale PICO-8 2x into 320x288
     * instead, matching the known-good pocket-8/openfpgaOS contract.
     */
    if (set_video_mode() != 0)
        return -1;

    memset(logical_framebuffer, 0, sizeof(logical_framebuffer));
    /* This clears all three retained scanout pages, including the borders. */
    of_video_clear(0);
    of_audio_init();
    audio_ring_capacity = of_audio_free();
    open_audio_coproc();
    return 0;
}

uint8_t *p8p_platform_framebuffer(void) {
    return logical_framebuffer;
}

void p8p_platform_present(const uint8_t *framebuffer, const uint8_t *palette) {
    uint8_t *dest = of_video_surface();
    p8p_viewport_t viewport;

    if (!dest)
        return;
    if (!framebuffer)
        framebuffer = logical_framebuffer;

    if (p8p_integer_viewport(active_mode.width, active_mode.height,
                             P8P_SCREEN_WIDTH, P8P_SCREEN_HEIGHT,
                             &viewport) == 0) {
        if (requested_scale && requested_scale < (unsigned)viewport.scale) {
            viewport.scale = (int)requested_scale;
            viewport.width = P8P_SCREEN_WIDTH * viewport.scale;
            viewport.height = P8P_SCREEN_HEIGHT * viewport.scale;
            viewport.x = ((int)active_mode.width - viewport.width) / 2;
            viewport.y = ((int)active_mode.height - viewport.height) / 2;
        }
        /* The known-good Pocket mode always gives us a 2x viewport. */
        if (viewport.scale == 2) {
            /* Resolve the palette and horizontal doubling once per frame,
             * then emit two doubled source pixels per 32-bit store. */
            uint32_t doubled[256];
            for (int index = 0; index < 256; ++index) {
                uint32_t color = palette ? palette[index & 15] : (uint32_t)index;
                doubled[index] = color | (color << 8);
            }
            uint8_t *first_row = dest +
                (uint32_t)viewport.y * active_mode.stride + viewport.x;
            int aligned = (((uintptr_t)first_row | active_mode.stride) & 3u) == 0;
            for (int source_y = 0; source_y < P8P_SCREEN_HEIGHT; ++source_y) {
                uint8_t *row0 = first_row +
                    (uint32_t)(source_y * 2) * active_mode.stride;
                const uint8_t *source = framebuffer +
                    (uint32_t)source_y * P8P_SCREEN_WIDTH;
                if (aligned) {
                    uint32_t *quads = (uint32_t *)row0;
                    for (int source_x = 0; source_x < P8P_SCREEN_WIDTH;
                         source_x += 2)
                        quads[source_x >> 1] = doubled[source[source_x]] |
                            (doubled[source[source_x + 1]] << 16);
                } else {
                    uint16_t *pairs = (uint16_t *)row0;
                    for (int source_x = 0; source_x < P8P_SCREEN_WIDTH; ++source_x)
                        pairs[source_x] = (uint16_t)doubled[source[source_x]];
                }
                memcpy(row0 + active_mode.stride, row0,
                       P8P_SCREEN_WIDTH * 2);
            }
        } else {
            for (int source_y = 0; source_y < P8P_SCREEN_HEIGHT; ++source_y) {
                for (int repeat_y = 0; repeat_y < viewport.scale; ++repeat_y) {
                    uint8_t *row = dest +
                        (uint32_t)(viewport.y + source_y * viewport.scale + repeat_y) *
                        active_mode.stride + viewport.x;
                    const uint8_t *source = framebuffer +
                        (uint32_t)source_y * P8P_SCREEN_WIDTH;
                    for (int source_x = 0; source_x < P8P_SCREEN_WIDTH; ++source_x) {
                        uint8_t color = palette ?
                            palette[source[source_x] & 15] : source[source_x];
                        for (int repeat_x = 0; repeat_x < viewport.scale; ++repeat_x)
                            *row++ = color;
                    }
                }
            }
        }
    }

    of_video_flip();
}

/* Audio is topped up once per main-loop pass.  Keep about 1.5x the time
 * between passes queued so long frames in CPU-heavy carts do not drain the
 * ring, while fast carts keep the original ~43 ms of latency. */
#define AUDIO_QUEUE_MIN 2048
#define AUDIO_QUEUE_MAX 8192
static int audio_target_frames = AUDIO_QUEUE_MIN;
static uint32_t audio_last_pump_us;

static void update_audio_target(void) {
    uint32_t now = of_time_us();
    if (audio_last_pump_us) {
        uint32_t gap_us = now - audio_last_pump_us;
        if (gap_us > 1000000u)
            gap_us = 1000000u;
        int wanted = (int)(gap_us * 48u / 1000u) * 3 / 2;
        if (wanted < AUDIO_QUEUE_MIN) wanted = AUDIO_QUEUE_MIN;
        if (wanted > AUDIO_QUEUE_MAX) wanted = AUDIO_QUEUE_MAX;
        if (wanted > audio_target_frames)
            audio_target_frames = wanted;  /* grow at once */
        else
            audio_target_frames -= (audio_target_frames - wanted) / 32;
    }
    audio_last_pump_us = now;
}

void p8p_platform_audio_pump(p8p_runtime_t *runtime) {
    int target_queued_frames;
    int free_frames;
    int queued_frames;

    if (audio_coproc) {
        /* The coprocessor makes the sound; pass on what the cart changed. */
        p8p_runtime_audio_sync(runtime);
        update_coproc_gain();
        return;
    }
    if (!runtime || audio_ring_capacity <= 0)
        return;
    update_audio_target();
    target_queued_frames = audio_target_frames;
    free_frames = of_audio_free();
    if (free_frames <= 0)
        return;
    queued_frames = audio_ring_capacity - free_frames;
    if (queued_frames < 0)
        queued_frames = 0;

    while (queued_frames < target_queued_frames && free_frames > 0) {
        int count = target_queued_frames - queued_frames;
        int written;
        if (count > 1024) count = 1024;
        if (count > free_frames) count = free_frames;
        if (audio_volume == 0 && !audio_paused) {
            /* Muted: keep music, notes and PCM moving without synthesizing
             * them, which frees the audio share of every frame. */
            p8p_runtime_audio_skip(runtime, (size_t)count);
            memset(audio_buffer, 0, (size_t)count * 2 * sizeof(*audio_buffer));
            audio_gain_q15 = 32768;
        } else if (!audio_paused || audio_gain_q15 > 0)
            p8p_runtime_audio_render(runtime, audio_buffer, (size_t)count);
        else
            memset(audio_buffer, 0, (size_t)count * 2 * sizeof(*audio_buffer));
        if (audio_volume == 0 && !audio_paused) {
            /* already silent */
        } else if (!audio_paused && audio_gain_q15 == 32768 &&
            audio_volume == 100) {
            /* Normal gameplay already has unity gain.  The old loop still
             * multiplied and divided every stereo sample, wasting a visible
             * part of BAS Escape's 6-8 ms audio budget. */
        } else if (!audio_paused && audio_gain_q15 == 32768) {
            int gain = 32768 * (int)audio_volume / 100;
            for (int frame = 0; frame < count; ++frame) {
                int16_t sample = (int16_t)(
                    ((int32_t)audio_buffer[frame * 2] * gain) >> 15);
                audio_buffer[frame * 2] = sample;
                audio_buffer[frame * 2 + 1] = sample;
            }
        } else {
            for (int frame = 0; frame < count; ++frame) {
                int target = audio_paused ? 0 : 32768;
                if (audio_gain_q15 < target) {
                    audio_gain_q15 += 32;
                    if (audio_gain_q15 > target) audio_gain_q15 = target;
                } else if (audio_gain_q15 > target) {
                    audio_gain_q15 -= 32;
                    if (audio_gain_q15 < target) audio_gain_q15 = target;
                }
                int gain = audio_gain_q15 * (int)audio_volume / 100;
                int16_t sample = (int16_t)(
                    ((int32_t)audio_buffer[frame * 2] * gain) >> 15);
                audio_buffer[frame * 2] = sample;
                audio_buffer[frame * 2 + 1] = sample;
            }
        }
        written = of_audio_write(audio_buffer, count);
        if (written <= 0)
            break;
        queued_frames += written;
        free_frames -= written;
    }
}

int p8p_platform_audio_queued_frames(void) {
    if (audio_coproc)
        return 1 << 20;  /* the coprocessor never waits on the CPU */
    int queued_frames = audio_ring_capacity - of_audio_free();
    return queued_frames < 0 ? 0 : queued_frames;
}

void p8p_platform_audio_set_paused(int paused) {
    audio_paused = paused != 0;
}

void p8p_platform_audio_set_volume(unsigned percent) {
    audio_volume = percent > 100 ? 100 : percent;
}

unsigned p8p_platform_set_scale(unsigned scale) {
    int want_native;

    if (scale > 2)
        scale = 2;
    /* AUTO and 2X use the 128x128 slot when the runtime has one; 1X keeps
     * the small centred image, which only the 320x288 mode can show. */
    want_native = scale != 1 && !native_video_unavailable;
    if (requested_scale != scale || want_native != native_video) {
        requested_scale = scale;
        if (want_native != native_video) {
            if (want_native)
                (void)set_native_video_mode();
            else
                (void)set_video_mode();
        }
        of_video_clear(0);
    }
    return requested_scale;
}

uint8_t p8p_platform_dim_color(uint8_t color) {
    if (color < 16)
        return (uint8_t)(16 + color);
    if (color >= 128 && color < 144)
        return (uint8_t)(32 + color - 128);
    return (uint8_t)(16 + (color & 15));
}

void p8p_platform_poll_input(p8p_physical_input_t *input) {
    if (!input)
        return;
    memset(input, 0, sizeof(*input));
    of_input_poll_p0();
#define MAP_BUTTON(of_button, p8p_button) do { \
    if (of_btn(of_button)) input->held |= p8p_button; \
    if (of_btn_pressed(of_button)) input->pressed |= p8p_button; \
    if (of_btn_released(of_button)) input->released |= p8p_button; \
} while (0)
    MAP_BUTTON(OF_BTN_LEFT, P8P_PHYS_LEFT);
    MAP_BUTTON(OF_BTN_RIGHT, P8P_PHYS_RIGHT);
    MAP_BUTTON(OF_BTN_UP, P8P_PHYS_UP);
    MAP_BUTTON(OF_BTN_DOWN, P8P_PHYS_DOWN);
    MAP_BUTTON(OF_BTN_A, P8P_PHYS_A);
    MAP_BUTTON(OF_BTN_B, P8P_PHYS_B);
    MAP_BUTTON(OF_BTN_X, P8P_PHYS_X);
    MAP_BUTTON(OF_BTN_Y, P8P_PHYS_Y);
    MAP_BUTTON(OF_BTN_L1, P8P_PHYS_L);
    MAP_BUTTON(OF_BTN_R1, P8P_PHYS_R);
    MAP_BUTTON(OF_BTN_START, P8P_PHYS_START);
    MAP_BUTTON(OF_BTN_SELECT, P8P_PHYS_SELECT);
#undef MAP_BUTTON
}

uint16_t p8p_platform_poll_physical(void) {
    p8p_physical_input_t input;
    p8p_platform_poll_input(&input);
    return input.held;
}

uint8_t p8p_platform_poll_buttons(void) {
    uint16_t physical = p8p_platform_poll_physical();
    uint8_t result = 0;

    if (physical & P8P_PHYS_LEFT) result |= P8P_BTN_LEFT;
    if (physical & P8P_PHYS_RIGHT) result |= P8P_BTN_RIGHT;
    if (physical & P8P_PHYS_UP) result |= P8P_BTN_UP;
    if (physical & P8P_PHYS_DOWN) result |= P8P_BTN_DOWN;

    /* Fake-08/libretro convention: bottom B is PICO-8 O, right A is X. */
    if (physical & (P8P_PHYS_B | P8P_PHYS_Y)) result |= P8P_BTN_O;
    if (physical & (P8P_PHYS_A | P8P_PHYS_X)) result |= P8P_BTN_X;
    if (physical & P8P_PHYS_START) result |= P8P_BTN_PAUSE;
    if (physical & P8P_PHYS_SELECT) result |= P8P_BTN_MENU;
    return result;
}

void p8p_platform_wait_frame(void) {
    of_video_wait_flip();
}

uint32_t p8p_platform_time_us(void) {
    return of_time_us();
}

void p8p_platform_sleep_us(uint32_t microseconds) {
    if (microseconds)
        usleep(microseconds);
}

void p8p_platform_exit(void) {
    of_exit();
}

#ifdef P8P_HAVE_OF_SAVESTATE
int p8p_platform_savestate_enable(uint32_t max_size) {
    return of_savestate_enable(max_size);
}

int p8p_platform_savestate_set_id(const void *id, uint32_t size) {
    return of_savestate_set_id(id, size);
}

int p8p_platform_savestate_poll(void) {
    switch (of_savestate_poll()) {
    case OF_SAVESTATE_SAVE: return P8P_SAVESTATE_SAVE;
    case OF_SAVESTATE_LOAD: return P8P_SAVESTATE_LOAD;
    default: return P8P_SAVESTATE_NONE;
    }
}

int p8p_platform_savestate_save(const void *blob, uint32_t size) {
    return of_savestate_save(blob, size);
}

int p8p_platform_savestate_load(void *buffer, uint32_t capacity) {
    int result = of_savestate_load(buffer, capacity);
    return result == OF_ERR_DENIED ? P8P_SAVESTATE_OTHER_GAME : result;
}

void p8p_platform_savestate_finish(int ok) {
    of_savestate_finish(ok);
}
#else
int p8p_platform_savestate_enable(uint32_t max_size) {
    (void)max_size;
    return -1;
}

int p8p_platform_savestate_set_id(const void *id, uint32_t size) {
    (void)id;
    (void)size;
    return -1;
}

int p8p_platform_savestate_poll(void) {
    return P8P_SAVESTATE_NONE;
}

int p8p_platform_savestate_save(const void *blob, uint32_t size) {
    (void)blob;
    (void)size;
    return -1;
}

int p8p_platform_savestate_load(void *buffer, uint32_t capacity) {
    (void)buffer;
    (void)capacity;
    return -1;
}

void p8p_platform_savestate_finish(int ok) {
    (void)ok;
}
#endif
