#include "p8p/cart.h"
#include "p8p/menu.h"
#include "p8p/pocket_glyphs.h"
#include "p8p/multicart.h"
#include "p8p/pico8_font.h"
#include "p8p/platform.h"
#include "p8p/runtime.h"
#include "p8p/scheduler.h"
#include "p8p/settings.h"
#include "p8p/state_store.h"
#include "p8p/system_input.h"
#ifdef P8P_PERF_LOG
#include "perf_log.h"
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int runtime_cartdata_load(void *userdata, const char *id,
                                 uint8_t *data, size_t size) {
    (void)userdata;
    return p8p_cartdata_load(id, data, size);
}

static int runtime_cartdata_save(void *userdata, const char *id,
                                 const uint8_t *data, size_t size) {
    (void)userdata;
    return p8p_cartdata_save(id, data, size);
}

static void fill_rect(uint8_t *fb, int x, int y, int width, int height,
                      uint8_t color) {
    for (int py = 0; py < height; ++py) {
        int dy = y + py;
        if ((unsigned)dy >= P8P_SCREEN_HEIGHT)
            continue;
        for (int px = 0; px < width; ++px) {
            int dx = x + px;
            if ((unsigned)dx < P8P_SCREEN_WIDTH)
                fb[dy * P8P_SCREEN_WIDTH + dx] = color;
        }
    }
}

static uint16_t error_glyph(unsigned char character);

static void draw_metric(uint8_t *fb, int x, int y, char label, uint8_t color,
                        unsigned value, int digits) {
    unsigned limit = digits == 3 ? 999u : 99u;
    unsigned divisor = digits == 3 ? 100u : 10u;

    if (value > limit) value = limit;
    fill_rect(fb, x, y, 5 + digits * 4, 7, 0);
    for (int glyph_index = 0; glyph_index <= digits; ++glyph_index) {
        unsigned char character = glyph_index == 0 ? (unsigned char)label :
            (unsigned char)('0' + (value / divisor) % 10u);
        uint16_t bits = error_glyph(character);
        for (int row = 0; row < 5; ++row)
            for (int column = 0; column < 3; ++column)
                if (bits & (1u << (14 - row * 3 - column)))
                    fb[(y + row + 1) * P8P_SCREEN_WIDTH +
                       x + 1 + glyph_index * 4 + column] = color;
        if (glyph_index > 0 && divisor > 1)
            divisor /= 10u;
    }
}

static void draw_profile(uint8_t *fb, unsigned logical_fps,
                         unsigned visible_fps, unsigned update_us,
                         unsigned draw_us, unsigned audio_us,
                         unsigned present_us, unsigned render_divisor,
                         unsigned lua_instructions, unsigned full_us,
                         const p8p_runtime_api_profile_t *apis) {
    draw_metric(fb, 0, 0,  'L', 7,  logical_fps, 2);
    draw_metric(fb, 0, 7,  'V', 6,  visible_fps, 2);
    draw_metric(fb, 0, 14, 'U', 11, (update_us + 500) / 1000, 2);
    draw_metric(fb, 0, 21, 'D', 8,  (draw_us + 500) / 1000, 2);
    draw_metric(fb, 0, 28, 'A', 9,  (audio_us + 500) / 1000, 2);
    draw_metric(fb, 0, 35, 'P', 12, (present_us + 500) / 1000, 2);
    draw_metric(fb, 0, 42, 'R', 14, render_divisor, 2);
    draw_metric(fb, 0, 49, 'K', 10, (lua_instructions + 500) / 1000, 3);
    /* The whole runtime step the frame-skip scheduler times: update and
     * draw plus audio serviced mid-frame, GC and frame setup.  It keeps
     * R1 while F + A + P fits the budget (30 ms at 30 fps). */
    draw_metric(fb, 0, 56, 'F', 13, (full_us + 500) / 1000, 2);
    if (apis) {
        draw_metric(fb, 18, 0,  'S', 12, apis->calls[P8P_API_SPRITE], 3);
        draw_metric(fb, 18, 7,  'G', 8,  apis->calls[P8P_API_GRAPHICS], 3);
        draw_metric(fb, 18, 14, 'M', 9,  apis->calls[P8P_API_MEMORY], 3);
        draw_metric(fb, 18, 21, 'C', 14, apis->calls[P8P_API_DRAW_STATE], 3);
        draw_metric(fb, 18, 28, 'T', 7,  apis->calls[P8P_API_TEXT], 3);
        draw_metric(fb, 18, 35, 'B', 11, apis->calls[P8P_API_INPUT], 3);
        draw_metric(fb, 18, 42, 'Q', 10, apis->calls[P8P_API_HELPER], 3);
    }
}

/* Error and overlay text use PICO-8's own 3x5 letter shapes.  Letters map
 * to the font's lowercase codes, which hold the shapes PICO-8 prints by
 * default; anything outside printable ASCII is blank. */
static uint16_t error_glyph(unsigned char character) {
    uint16_t bits = 0;
    if (character < 32 || character > 126)
        return 0;
    if (character >= 'A' && character <= 'Z')
        character = (unsigned char)(character + ('a' - 'A'));
    for (int row = 0; row < 5; ++row)
        for (int column = 0; column < 3; ++column)
            if ((p8p_pico8_font[character * 8 + row] >> column) & 1)
                bits |= (uint16_t)(1u << (14 - row * 3 - column));
    return bits;
}

static void draw_error_text(uint8_t *fb, int x, int y, const char *value,
                            uint8_t color) {
    while (value && *value && x <= P8P_SCREEN_WIDTH - 3) {
        uint16_t bits = error_glyph((unsigned char)*value++);
        for (int row = 0; row < 5; ++row)
            for (int column = 0; column < 3; ++column)
                if (bits & (1u << (14 - row * 3 - column)))
                    fb[(y + row) * P8P_SCREEN_WIDTH + x + column] = color;
        x += 4;
    }
}

static void draw_runtime_error_frame(uint8_t *fb, const char *message) {
    char line[31];
    int line_length = 0;
    int y = 15;

    memset(fb, 0, P8P_SCREEN_WIDTH * P8P_SCREEN_HEIGHT);
    fill_rect(fb, 0, 0, 128, 3, 8);
    fill_rect(fb, 0, 125, 128, 3, 8);
    fill_rect(fb, 0, 0, 3, 128, 8);
    fill_rect(fb, 125, 0, 3, 128, 8);
    draw_error_text(fb, 6, 6, "RUNTIME ERROR", 8);

    while (message && *message && y <= 108) {
        unsigned char c = (unsigned char)*message++;
        if (c == '\n' || line_length == 30) {
            line[line_length] = '\0';
            draw_error_text(fb, 4, y, line, 7);
            y += 7;
            line_length = 0;
            if (c == '\n')
                continue;
        }
        line[line_length++] = c >= 32 && c < 127 ? (char)c : '?';
    }
    if (line_length && y <= 108) {
        line[line_length] = '\0';
        draw_error_text(fb, 4, y, line, 7);
    }
    p8p_menu_draw_text(fb, 64 - p8p_menu_text_width(P8P_ICON_SELECT " MENU") / 2,
                       117, P8P_ICON_SELECT " MENU", 6);
}

static uint32_t smooth_time(uint32_t average, uint32_t sample) {
    return average ? (average * 7u + sample) / 8u : sample;
}

typedef struct runtime_profile {
    uint32_t update_start_us;
    uint32_t draw_start_us;
    uint32_t average_update_us;
    uint32_t average_draw_us;
} runtime_profile_t;

static void runtime_profile_event(void *userdata,
                                  p8p_runtime_profile_event_t event) {
    runtime_profile_t *profile = (runtime_profile_t *)userdata;
    uint32_t now_us;

    if (!profile)
        return;
    now_us = p8p_platform_time_us();
    switch (event) {
    case P8P_PROFILE_UPDATE_BEGIN:
        profile->update_start_us = now_us;
        break;
    case P8P_PROFILE_UPDATE_END:
        profile->average_update_us = smooth_time(
            profile->average_update_us, now_us - profile->update_start_us);
        break;
    case P8P_PROFILE_DRAW_BEGIN:
        profile->draw_start_us = now_us;
        break;
    case P8P_PROFILE_DRAW_END:
        profile->average_draw_us = smooth_time(
            profile->average_draw_us, now_us - profile->draw_start_us);
        break;
    }
}

/* Carts' O and X prompts show the Pocket buttons they are mapped to.  Set
 * before a cart loads too, so prompts printed in _init() use its mapping. */
static const p8p_control_profile_t *apply_button_glyphs(
    p8p_runtime_t *runtime, const p8p_settings_t *settings,
    const p8p_cart_hash_t *cart_hash) {
    const p8p_control_profile_t *controls =
        p8p_settings_controls(settings, cart_hash, NULL);
    p8p_runtime_set_button_glyphs(
        runtime,
        settings->pocket_glyphs ?
            p8p_menu_button_glyph(controls->physical[P8P_ACTION_O]) : NULL,
        settings->pocket_glyphs ?
            p8p_menu_button_glyph(controls->physical[P8P_ACTION_X]) : NULL);
    return controls;
}

/* A multicart load() runs the child's top-level code and _init() inside
 * p8p_multicart_poll, so its glyphs are set from the multicart loader. */
typedef struct glyph_preload {
    p8p_runtime_t *runtime;
    const p8p_settings_t *settings;
} glyph_preload_t;

static void preload_button_glyphs(void *userdata, const p8p_cart_t *cart) {
    const glyph_preload_t *preload = (const glyph_preload_t *)userdata;
    p8p_cart_hash_t cart_hash;
    p8p_cart_content_hash(cart, &cart_hash);
    apply_button_glyphs(preload->runtime, preload->settings, &cart_hash);
}

static void set_diagnostics(p8p_runtime_t *runtime, int *visible,
                            runtime_profile_t *profile,
                            uint32_t *average_instructions,
                            int enabled) {
    *visible = enabled != 0;
    memset(profile, 0, sizeof(*profile));
    *average_instructions = 0;
#ifdef P8P_PERF_LOG
    enabled = 1;  /* the perf log needs update/draw timings at all times */
#endif
    p8p_runtime_set_profile_hook(runtime,
        enabled ? runtime_profile_event : NULL,
        enabled ? profile : NULL);
}

typedef struct input_latch {
    p8p_physical_input_t pending;
    uint16_t previous_held;
    uint32_t last_poll_us;
    p8p_runtime_t *runtime;
    const p8p_control_profile_t *controls;
    uint16_t suppressed;
    uint32_t instruction_hooks;
} input_latch_t;

/* Returns whether it sampled, which is at most once per 4 ms unless forced. */
static int input_latch_poll(input_latch_t *latch, int force) {
    p8p_physical_input_t sample;
    uint32_t now_us;

    if (!latch)
        return 0;
    now_us = p8p_platform_time_us();
    if (!force && now_us - latch->last_poll_us < 4000u)
        return 0;
    p8p_platform_poll_input(&sample);
    sample.pressed |= sample.held & (uint16_t)~latch->previous_held;
    sample.released |= latch->previous_held & (uint16_t)~sample.held;
    latch->pending.held = sample.held;
    latch->pending.pressed |= sample.pressed;
    latch->pending.released |= sample.released;
    latch->previous_held = sample.held;
    latch->last_poll_us = now_us;
    return 1;
}

/* The loop refills audio once per pass, and the queue is kept short because
 * sound effects share it, so one step longer than the queue would silence
 * the music.  16 ms of audio left is below what a frame that merely runs late
 * reaches, and leaves time to render the refill before the queue empties. */
#define AUDIO_REFILL_MID_STEP_FRAMES 768

static void input_latch_service(void *userdata) {
    input_latch_t *latch = (input_latch_t *)userdata;
    if (latch)
        ++latch->instruction_hooks;
    if (input_latch_poll(latch, 0) && latch->runtime &&
        p8p_platform_audio_queued_frames() < AUDIO_REFILL_MID_STEP_FRAMES)
        p8p_platform_audio_pump(latch->runtime);
    if (latch && latch->runtime && latch->controls) {
        uint16_t physical = latch->pending.held &
                            (uint16_t)~latch->suppressed;
        if (physical & P8P_PHYS_SELECT)
            physical &= (uint16_t)~P8P_PHYS_X;
        p8p_runtime_set_live_buttons(
            latch->runtime, p8p_controls_map(latch->controls, physical));
    }
}

static void input_latch_take(input_latch_t *latch,
                             p8p_physical_input_t *input) {
    input_latch_poll(latch, 1);
    *input = latch->pending;
    latch->pending.pressed = 0;
    latch->pending.released = 0;
}

/* Slow frames spend most of their time outside Lua, so keep sampling through
 * the wait as well: a tap that fits inside the sleep must still be latched. */
static void sleep_while_polling(input_latch_t *latch, uint32_t duration_us) {
    uint32_t deadline_us = p8p_platform_time_us() + duration_us;
    int32_t remaining_us;

    while ((remaining_us = (int32_t)(deadline_us -
                                     p8p_platform_time_us())) > 0) {
        p8p_platform_sleep_us(remaining_us < 4000 ?
                              (uint32_t)remaining_us : 4000u);
        input_latch_poll(latch, 1);
    }
}

static uint8_t status_color(const p8p_cart_info_t *cart) {
    if (!cart->valid)
        return 8;
    switch (cart->kind) {
    case P8P_CART_TEXT: return 11;
    case P8P_CART_PNG: return 12;
    case P8P_CART_ZIP: return 9;
    default: return 8;
    }
}

static void draw_bringup_frame(uint8_t *fb, const p8p_cart_info_t *cart,
                               int cursor_x, int cursor_y, int phase) {
    uint8_t border = status_color(cart);

    memset(fb, 1, P8P_SCREEN_WIDTH * P8P_SCREEN_HEIGHT);
    fill_rect(fb, 0, 0, 128, 4, border);
    fill_rect(fb, 0, 124, 128, 4, border);
    fill_rect(fb, 0, 0, 4, 128, border);
    fill_rect(fb, 124, 0, 4, 128, border);

    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            uint8_t color = (uint8_t)(8 + ((x + y + phase) & 7));
            fill_rect(fb, 32 + x * 8, 32 + y * 8, 8, 8, color);
        }
    }

    fill_rect(fb, cursor_x - 2, cursor_y - 2, 5, 5, 7);
    fill_rect(fb, cursor_x - 1, cursor_y - 1, 3, 3, border);
}

/* A short line drawn over the game after a native load the Pocket can only
 * report as "Load failed" (for now: a Memory taken in another cart). */
#define STATE_NOTICE_US 3000000u
static const char *g_state_notice;
static uint32_t g_state_notice_until_us;

static void draw_state_notice(uint8_t *fb) {
    fill_rect(fb, 0, 119, 128, 9, 0);
    draw_error_text(fb, 2, 121, g_state_notice, 7);
}

/* Answer the Pocket's own save states (Memories, sleep/wake), outside the
 * in-game menu's slots.  Returns 1 when a state was restored. */
static int service_savestate(p8p_runtime_t *runtime, int running,
                             const p8p_cart_hash_t *cart_hash) {
    int request = p8p_platform_savestate_poll();
    uint8_t *blob = NULL;
    uint32_t size = 0;
    int length;
    int result;

    if (request == P8P_SAVESTATE_NONE)
        return 0;
    if (!running) {
        p8p_platform_savestate_finish(0);
        return 0;
    }
    if (request == P8P_SAVESTATE_SAVE) {
        /* Sleep may be followed by power-off: get cartdata to the card. */
        p8p_runtime_flush_cartdata(runtime);
        result = p8p_state_serialize(cart_hash, runtime, &blob, &size);
        if (result == 0) {
            /* The Pocket reads back the whole declared size, so declare
             * just this state's size for the hand-over, then the maximum
             * again for the next request. */
            p8p_platform_savestate_enable(size);
            result = p8p_platform_savestate_save(blob, size);
            p8p_platform_savestate_enable(P8P_STATE_BLOB_MAX);
        }
        if (result != 0) {
            printf("pico8pocket: native save state refused (%d)\n", result);
            p8p_platform_savestate_finish(0);
        }
        free(blob);
        return 0;
    }
    blob = (uint8_t *)malloc(P8P_STATE_BLOB_MAX);
    if (!blob) {
        p8p_platform_savestate_finish(0);
        return 0;
    }
    length = p8p_platform_savestate_load(blob, P8P_STATE_BLOB_MAX);
    if (length <= 0) {
        /* The OS has already reported the failure. */
        printf("pico8pocket: native state rejected by OS (%d)\n", length);
        if (length == P8P_SAVESTATE_OTHER_GAME) {
            g_state_notice = p8p_state_load_notice(P8P_STATE_OTHER_CART);
            g_state_notice_until_us = 0;
        }
        free(blob);
        return 0;
    }
    result = p8p_state_deserialize(cart_hash, runtime, blob,
                                   (uint32_t)length);
    free(blob);
    if (result != 0) {
        printf("pico8pocket: native state load failed (%d)\n", result);
        g_state_notice = p8p_state_load_notice(result);
        g_state_notice_until_us = 0;
    }
    p8p_platform_savestate_finish(result == 0);
    return result == 0;
}

/*
 * The cart slot is user-reloadable without a core restart: picking another
 * cart in Core Settings swaps the file behind the slot while the app runs.
 * Nothing announces the change, so the app compares the slot's size and the
 * hash of its last bytes once a second.  Text and PNG carts share their
 * opening bytes, so the tail is the part that tells two carts apart.
 */
#define CART_SLOT_CHECK_US 1000000u
#define CART_SIGNATURE_TAIL 512

typedef struct cart_signature {
    long size;
    uint32_t tail_hash;
} cart_signature_t;

#define CART_SLOT_ID 4u

/*
 * After the host swaps the file, openfpgaOS's stdio reads of the slot are
 * unreliable.  On a Pocket, with a 77,497-byte cart replacing a 3,988-byte
 * one, 64-byte fread()s at offsets 0 and 70000 succeeded while 3900, 3988
 * and 4096 failed, and a whole-file read returned nothing.  ftell() still
 * reports the new size, and the OS's direct DMA read returns the new file
 * from start to end, so slot contents are read that way on the Pocket.
 */
static int read_slot_bytes(const char *path, long offset, void *dest,
                           size_t length) {
#ifdef OF_PC
    FILE *file = fopen(path, "rb");
    size_t count;
    if (!file)
        return -1;
    if (fseek(file, offset, SEEK_SET) != 0) {
        fclose(file);
        return -1;
    }
    count = fread(dest, 1, length, file);
    fclose(file);
    return count == length ? 0 : -1;
#else
    (void)path;
    return p8p_platform_read_slot(CART_SLOT_ID, (uint32_t)offset, dest,
                                  (uint32_t)length);
#endif
}

static long slot_size(const char *path) {
    FILE *file = fopen(path, "rb");
    long size = -1;
    if (!file)
        return -1;
    if (fseek(file, 0, SEEK_END) == 0)
        size = ftell(file);
    fclose(file);
    return size;
}

static int read_cart_signature(const char *path, cart_signature_t *out) {
    unsigned char tail[CART_SIGNATURE_TAIL];
    long start;
    size_t count;
    if ((out->size = slot_size(path)) < 0)
        return -1;
    start = out->size > CART_SIGNATURE_TAIL ? out->size - CART_SIGNATURE_TAIL : 0;
    count = (size_t)(out->size - start);
    if (count && read_slot_bytes(path, start, tail, count) != 0)
        return -1;
    out->tail_hash = 2166136261u;
    for (size_t index = 0; index < count; ++index)
        out->tail_hash = (out->tail_hash ^ tail[index]) * 16777619u;
    return 0;
}

static int load_slot_cart(const char *path, p8p_cart_info_t *info,
                          p8p_cart_t *cart) {
    long size = slot_size(path);
    uint8_t *data;
    int result = -1;
    if (size <= 0 || !(data = (uint8_t *)malloc((size_t)size)))
        return -1;
    if (read_slot_bytes(path, 0, data, (size_t)size) == 0 &&
        p8p_cart_probe_memory(data, (size_t)size, (uint64_t)size, info) == 0 &&
        info->valid) {
        if (info->kind == P8P_CART_TEXT)
            result = p8p_cart_load_text_memory(data, (size_t)size, cart);
        else if (info->kind == P8P_CART_PNG)
            result = p8p_cart_load_png_memory(data, (size_t)size, cart);
    }
    free(data);
    return result;
}

int main(int argc, char **argv) {
    /* Slot 0 is the APF instance descriptor used to launch openfpgaOS. */
    const char *cart_path = "slot:4";
    p8p_cart_info_t cart = {0};
    p8p_cart_t loaded_cart = {0};
    p8p_runtime_t *runtime = NULL;
    p8p_menu_t *menu = NULL;
    p8p_multicart_t *multicart = NULL;
    p8p_settings_t settings;
    p8p_cart_hash_t cart_hash = {{0}};
    uint8_t *framebuffer;
    int cursor_x = 64;
    int cursor_y = 64;
    int phase = 0;
    int running = 0;
    int runtime_failed = 0;
    int menu_open = 0;
    int diagnostics_visible = 0;
    int render_divisor = 1;
    int render_phase = 0;
    int probe_frames = 0;
    int overload_frames = 0;
    int recovery_frames = 0;
    char runtime_error[256] = {0};
    uint16_t previous_physical = 0;
    uint16_t suppress_buttons = 0;
    input_latch_t input_latch = {0};
    uint32_t next_frame_us;
    uint32_t previous_frame_us;
    uint32_t average_period_us = 0;
    uint32_t average_draw_runtime_us = 0;
    uint32_t average_update_runtime_us = 0;
    uint32_t average_audio_us = 0;
    uint32_t average_present_us = 0;
    uint32_t average_instructions = 0;
    runtime_profile_t runtime_profile = {0};
    cart_signature_t cart_signature = {-1, 0};
    uint32_t cart_checked_us;
    const char *pack_path = "slot:20";
    glyph_preload_t glyph_preload = {NULL, &settings};

#ifdef OF_PC
    if (argc > 1)
        cart_path = argv[1];
#else
    (void)argc;
    (void)argv;
#endif

    if (p8p_platform_init() != 0) {
        printf("pico8pocket: video initialization failed\n");
        return 1;
    }
    p8p_settings_load(&settings);
    settings.scale = (uint8_t)p8p_platform_set_scale(settings.scale);
    p8p_platform_audio_set_volume(settings.muted ? 0 : settings.volume);

    if (read_cart_signature(cart_path, &cart_signature) != 0)
        cart_signature.size = -1;
    if (p8p_cart_probe_file(cart_path, &cart) != 0)
        memset(&cart, 0, sizeof(cart));

    printf("pico8pocket: cart=%s valid=%d size=%llu\n",
           p8p_cart_kind_name(cart.kind), cart.valid,
           (unsigned long long)cart.file_size);

    if ((cart.kind == P8P_CART_TEXT || cart.kind == P8P_CART_PNG) && cart.valid &&
        p8p_cart_load_file(cart_path, &loaded_cart) == 0) {
        runtime = p8p_runtime_create();
        if (runtime) {
#ifdef OF_PC
            pack_path = getenv("P8P_BBS_PACK");
            if (!pack_path)
                pack_path = "bbs.p8pack";
#endif
            multicart = p8p_multicart_create(runtime, &loaded_cart, pack_path);
            glyph_preload.runtime = runtime;
            p8p_multicart_set_preload(multicart, preload_button_glyphs,
                                      &glyph_preload);
        }
        p8p_cart_content_hash(&loaded_cart, &cart_hash);
        if (runtime) {
            /* Load rejections need the same Select-menu recovery as errors
             * reached during gameplay. */
            menu = p8p_menu_create(&settings, &cart_hash,
                                   p8p_cart_kind_name(cart.kind));
            if (!menu)
                printf("pico8pocket: system menu allocation failed\n");
        }
        if (runtime)
            p8p_runtime_set_cartdata_hooks(runtime, runtime_cartdata_load,
                                           runtime_cartdata_save, NULL);
        if (runtime)
            apply_button_glyphs(runtime, &settings, &cart_hash);
        if (runtime && p8p_runtime_load(runtime, &loaded_cart) == 0) {
            running = 1;
            /* The OS then refuses another cart's Memory before it is
             * copied out; the state's own cart hash still backs it up. */
            p8p_platform_savestate_set_id(cart_hash.bytes,
                                          sizeof cart_hash.bytes);
            if (p8p_platform_savestate_enable(P8P_STATE_BLOB_MAX) != 0)
                printf("pico8pocket: save states unavailable\n");
            p8p_runtime_set_service_hook(runtime, input_latch_service,
                                         &input_latch);
            printf("pico8pocket: z8lua cart started at %d fps\n",
                   p8p_runtime_target_fps(runtime));
        } else {
            printf("pico8pocket: runtime load failed: %s\n",
                   runtime ? p8p_runtime_error(runtime) : "out of memory");
            snprintf(runtime_error, sizeof(runtime_error), "%s",
                     runtime ? p8p_runtime_error(runtime) : "out of memory");
            runtime_failed = 1;
        }
    }

    framebuffer = p8p_platform_framebuffer();
    next_frame_us = p8p_platform_time_us();
    previous_frame_us = next_frame_us;
    cart_checked_us = next_frame_us;
    for (;;) {
        const uint8_t *present_framebuffer = framebuffer;
        const uint8_t *present_palette = NULL;
        uint32_t frame_start_us = p8p_platform_time_us();
        uint32_t measured_period_us = frame_start_us - previous_frame_us;
        previous_frame_us = frame_start_us;
        if (measured_period_us >= 5000u && measured_period_us < 1000000u) {
            average_period_us = average_period_us ?
                (average_period_us * 7u + measured_period_us) / 8u :
                measured_period_us;
        }
        p8p_physical_input_t physical_input;
        uint16_t physical;
        uint16_t physical_pressed;
        uint8_t buttons;
        int target_fps = 60;
        int menu_opened_this_frame = 0;
        int drew_game_frame = 1;
        int present_required = 1;
        enum p8p_system_input_action system_action;

        /* A load request has already stopped Lua. Resolve it here, outside
         * every VM callback, before polling native Memory requests. */
        if (running && p8p_runtime_cart_request(runtime)) {
            p8p_platform_audio_set_paused(1);
            int switched = p8p_multicart_poll(multicart, runtime_error,
                                               sizeof(runtime_error));
            if (switched > 0) {
                p8p_cart_content_hash(&loaded_cart, &cart_hash);
                p8p_platform_savestate_set_id(cart_hash.bytes,
                                              sizeof(cart_hash.bytes));
                p8p_menu_destroy(menu);
                menu = p8p_menu_create(&settings, &cart_hash, "p8 / BBS");
                p8p_runtime_set_service_hook(runtime, input_latch_service,
                                             &input_latch);
                runtime_failed = 0;
                runtime_error[0] = '\0';
                render_divisor = 1;
                render_phase = probe_frames = overload_frames = recovery_frames = 0;
                average_period_us = average_draw_runtime_us = average_update_runtime_us = 0;
                average_audio_us = average_present_us = average_instructions = 0;
                memset(&runtime_profile, 0, sizeof(runtime_profile));
                memset(&input_latch.pending, 0, sizeof(input_latch.pending));
                next_frame_us = previous_frame_us = p8p_platform_time_us();
            } else if (switched < 0) {
                running = 0;
                runtime_failed = 1;
                printf("pico8pocket: offline cartridge load failed: %s\n", runtime_error);
            }
            menu_open = 0;
            suppress_buttons |= previous_physical;
            p8p_platform_audio_set_paused(0);
        }

        cart_signature_t current_signature;
        if (runtime && frame_start_us - cart_checked_us >= CART_SLOT_CHECK_US) {
            cart_checked_us = frame_start_us;
            if (read_cart_signature(cart_path, &current_signature) == 0 &&
                (current_signature.size != cart_signature.size ||
                 current_signature.tail_hash != cart_signature.tail_hash)) {
                p8p_cart_info_t next_info = {0};
                p8p_cart_t next_cart = {0};
                cart_signature = current_signature;
                p8p_platform_audio_set_paused(1);
                if (running)
                    p8p_runtime_flush_cartdata(runtime);
                printf("pico8pocket: cart slot changed, %ld bytes\n",
                       cart_signature.size);
                if (load_slot_cart(cart_path, &next_info, &next_cart) != 0) {
                    p8p_cart_destroy(&next_cart);
                    /* Retry on the next check: the slot may still be
                     * mid-write. */
                    cart_signature.size = -1;
                    running = 0;
                    runtime_failed = 1;
                    snprintf(runtime_error, sizeof(runtime_error),
                             "The selected cartridge could not be read.");
                } else {
                    /* The session points at the active cart, so it goes
                     * first, along with any parents of a multicart. */
                    p8p_multicart_destroy(multicart);
                    p8p_cart_destroy(&loaded_cart);
                    loaded_cart = next_cart;
                    cart = next_info;
                    multicart = p8p_multicart_create(runtime, &loaded_cart,
                                                     pack_path);
                    p8p_multicart_set_preload(multicart, preload_button_glyphs,
                                              &glyph_preload);
                    p8p_cart_content_hash(&loaded_cart, &cart_hash);
                    p8p_menu_destroy(menu);
                    menu = p8p_menu_create(&settings, &cart_hash,
                                           p8p_cart_kind_name(cart.kind));
                    apply_button_glyphs(runtime, &settings, &cart_hash);
                    if (p8p_runtime_load(runtime, &loaded_cart) == 0) {
                        running = 1;
                        runtime_failed = 0;
                        runtime_error[0] = '\0';
                        p8p_platform_savestate_set_id(cart_hash.bytes,
                                                      sizeof(cart_hash.bytes));
                        p8p_platform_savestate_enable(P8P_STATE_BLOB_MAX);
                        p8p_runtime_set_service_hook(runtime, input_latch_service,
                                                     &input_latch);
                    } else {
                        running = 0;
                        runtime_failed = 1;
                        snprintf(runtime_error, sizeof(runtime_error), "%s",
                                 p8p_runtime_error(runtime));
                    }
                }
                render_divisor = 1;
                render_phase = probe_frames = overload_frames = recovery_frames = 0;
                average_period_us = average_draw_runtime_us = average_update_runtime_us = 0;
                average_audio_us = average_present_us = average_instructions = 0;
                memset(&runtime_profile, 0, sizeof(runtime_profile));
                memset(&input_latch.pending, 0, sizeof(input_latch.pending));
                menu_open = 0;
                suppress_buttons |= previous_physical;
                next_frame_us = previous_frame_us = p8p_platform_time_us();
                p8p_platform_audio_set_paused(0);
            }
        }

        if (service_savestate(runtime, running, &cart_hash) && menu_open) {
            menu_open = 0;
            suppress_buttons = previous_physical;
            p8p_platform_audio_set_paused(0);
        }
        input_latch_take(&input_latch, &physical_input);
        physical = physical_input.held;
        physical_pressed = physical_input.pressed |
                           (physical & (uint16_t)~previous_physical);
        suppress_buttons &= physical;

        system_action = p8p_system_input_update(
            physical, physical_pressed, menu_open);
        if ((running || runtime_failed) &&
            system_action == P8P_SYSTEM_INPUT_TOGGLE_DIAGNOSTICS) {
            set_diagnostics(runtime, &diagnostics_visible, &runtime_profile,
                            &average_instructions, !diagnostics_visible);
            suppress_buttons |= physical | physical_pressed;
            if (menu_open) {
                menu_open = 0;
                p8p_platform_audio_set_paused(0);
            }
        } else if ((running || runtime_failed) && menu &&
                   system_action == P8P_SYSTEM_INPUT_OPEN_MENU &&
                   !menu_open) {
            p8p_runtime_flush_cartdata(runtime);
            menu_open = 1;
            menu_opened_this_frame = 1;
            p8p_platform_audio_set_paused(1);
            p8p_menu_open(menu, runtime, physical, running);
        }

        const p8p_control_profile_t *controls =
            apply_button_glyphs(runtime, &settings, &cart_hash);
        input_latch.runtime = runtime;
        input_latch.controls = controls;
        input_latch.suppressed = suppress_buttons;
        uint16_t game_physical = (physical | physical_pressed) &
                                 (uint16_t)~suppress_buttons;
        if ((physical | physical_pressed) & P8P_PHYS_SELECT)
            game_physical &= (uint16_t)~P8P_PHYS_X;
        /* Released and pressed again inside one slow frame: show this step
         * the release, so the next one sees a new press and not a held one. */
        game_physical &= (uint16_t)~(physical_input.released &
                                     physical_input.pressed & physical &
                                     previous_physical);
        buttons = p8p_controls_map(controls, game_physical);

        if (menu_open && (running || runtime_failed) &&
            !menu_opened_this_frame) {
            enum p8p_menu_action action =
                p8p_menu_update(menu, runtime, physical, physical_pressed,
                                buttons);
            present_framebuffer = p8p_menu_framebuffer(menu);
            present_palette = NULL;
            if (action == P8P_MENU_CLOSE) {
                menu_open = 0;
                suppress_buttons = physical;
                p8p_platform_audio_set_paused(0);
            } else if (action == P8P_MENU_RESTART) {
                if ((multicart ? p8p_multicart_restart(multicart) :
                     p8p_runtime_load(runtime, &loaded_cart)) != 0) {
                    printf("pico8pocket: restart failed: %s\n",
                           p8p_runtime_error(runtime));
                    running = 0;
                    runtime_failed = 1;
                    snprintf(runtime_error, sizeof(runtime_error), "%s",
                             p8p_runtime_error(runtime));
                } else {
                    running = 1;
                    runtime_failed = 0;
                    runtime_error[0] = '\0';
                    render_divisor = 1;
                    probe_frames = 0;
                    render_phase = 0;
                    overload_frames = 0;
                    recovery_frames = 0;
                    average_draw_runtime_us = 0;
                    average_update_runtime_us = 0;
                    memset(&runtime_profile, 0, sizeof(runtime_profile));
                    average_instructions = 0;
                }
                menu_open = 0;
                suppress_buttons = physical;
                p8p_platform_audio_set_paused(0);
            } else if (action == P8P_MENU_EXIT) {
                p8p_platform_exit();
            } else if (action == P8P_MENU_CART_ERROR) {
                printf("pico8pocket: runtime error: %s\n",
                       p8p_runtime_error(runtime));
                running = 0;
                runtime_failed = 1;
                snprintf(runtime_error, sizeof(runtime_error), "%s",
                         p8p_runtime_error(runtime));
                menu_open = 0;
                suppress_buttons = physical;
                p8p_platform_audio_set_paused(0);
            }
        } else if (menu_open && (running || runtime_failed)) {
            present_framebuffer = p8p_menu_framebuffer(menu);
            present_palette = NULL;
        } else if (!menu_open && running) {
            uint32_t runtime_start_us = p8p_platform_time_us();
            uint32_t instruction_hooks_before = input_latch.instruction_hooks;
            target_fps = p8p_runtime_target_fps(runtime);
            if (render_divisor > 1) {
                drew_game_frame = render_phase == 0;
                render_phase = (render_phase + 1) % render_divisor;
            } else {
                uint32_t period_us = target_fps == 30 ? 33333u : 16667u;
                drew_game_frame = 1;
                render_phase = 0;
                /* Update-only cost is measured only on frames that skip
                 * drawing.  A spike (Kiloman loads a room inside _update)
                 * can push the estimate high enough to select divisor 1,
                 * which then never measures it again.  While still over
                 * budget, skip one draw in 15 to refresh it. */
                if (average_draw_runtime_us > period_us &&
                    ++probe_frames >= 15) {
                    probe_frames = 0;
                    drew_game_frame = 0;
                }
            }
#ifdef P8P_PERF_LOG
            p8p_perf_counters_begin();
#endif
            int step_failed = p8p_runtime_step_with_draw(runtime, buttons,
                                                         drew_game_frame);
#ifdef P8P_PERF_LOG
            p8p_perf_counters_end();
#endif
            if (step_failed != 0) {
                printf("pico8pocket: runtime error: %s\n",
                       p8p_runtime_error(runtime));
                running = 0;
                runtime_failed = 1;
                snprintf(runtime_error, sizeof(runtime_error), "%s",
                         p8p_runtime_error(runtime));
            } else if (menu && p8p_runtime_take_pause_request(runtime)) {
                p8p_runtime_flush_cartdata(runtime);
                menu_open = 1;
                menu_opened_this_frame = 1;
                p8p_platform_audio_set_paused(1);
                p8p_menu_open_pause(menu, runtime, physical, buttons);
            }
            uint32_t runtime_us = p8p_platform_time_us() - runtime_start_us;
            if (diagnostics_visible) {
                uint32_t hook_count = input_latch.instruction_hooks -
                                      instruction_hooks_before;
                average_instructions = smooth_time(
                    average_instructions, hook_count * 8192u);
            }
            if (drew_game_frame)
                average_draw_runtime_us = smooth_time(
                    average_draw_runtime_us, runtime_us);
            else if (render_divisor == 1 &&
                     runtime_us < average_update_runtime_us)
                /* A probe: let a stale spike decay quickly. */
                average_update_runtime_us =
                    (average_update_runtime_us + runtime_us) / 2u;
            else
                average_update_runtime_us = smooth_time(
                    average_update_runtime_us, runtime_us);
            if (running) {
                /* An update-only frame shows nothing unless a state
                 * notice is up, so skip the screen-mode transform. */
                if (drew_game_frame || g_state_notice)
                    present_framebuffer =
                        p8p_runtime_display_framebuffer(runtime);
                present_palette = p8p_runtime_screen_palette(runtime);
                if (drew_game_frame && average_draw_runtime_us) {
                    int desired = p8p_render_divisor_for_load(
                        target_fps, average_draw_runtime_us,
                        average_update_runtime_us, average_audio_us,
                        average_present_us);
                    if (desired > render_divisor) {
                        recovery_frames = 0;
                        if (++overload_frames >= 3) {
                            render_divisor = desired;
                            render_phase = 0;
                            overload_frames = 0;
                        }
                    } else if (desired < render_divisor) {
                        overload_frames = 0;
                        if (++recovery_frames >= 6) {
                            /* Timings are already smoothed and have now stayed
                             * below the lower-load threshold for six rendered
                             * frames.  Return directly to the divisor they can
                             * sustain: stepping 4->3->2->1 left particle-heavy
                             * carts visibly blurry/jerky for almost a second
                             * after an effect had ended. */
                            render_divisor = desired;
                            render_phase = 0;
                            recovery_frames = 0;
                        }
                    } else {
                        overload_frames = 0;
                        recovery_frames = 0;
                    }
                }
                /* Do not let the profiler force extra hardware flips: it
                 * refreshes with the same cadence as visible game frames. */
                present_required = drew_game_frame;
            }
        }
        if (!running && !menu_open) {
            if (runtime_failed) {
                draw_runtime_error_frame(framebuffer, runtime_error);
            } else {
                if ((buttons & P8P_BTN_LEFT) && cursor_x > 5) --cursor_x;
                if ((buttons & P8P_BTN_RIGHT) && cursor_x < 122) ++cursor_x;
                if ((buttons & P8P_BTN_UP) && cursor_y > 5) --cursor_y;
                if ((buttons & P8P_BTN_DOWN) && cursor_y < 122) ++cursor_y;
                if (buttons & P8P_BTN_O) phase = (phase + 1) & 7;
                if (buttons & P8P_BTN_X) phase = (phase - 1) & 7;
                draw_bringup_frame(framebuffer, &cart, cursor_x, cursor_y,
                                   phase);
            }
            present_framebuffer = framebuffer;
            present_palette = NULL;
            present_required = 1;
        }
#ifdef P8P_PERF_LOG
        if (running && !menu_open && average_period_us) {
            static int log_started;
            uint32_t now = p8p_platform_time_us();
            p8p_perf_sample_t sample;
            unsigned logical = 1000000u / average_period_us;
            if (!log_started) {
                p8p_perf_log_start(now);
                log_started = 1;
            }
            /* Cheap (two stores); re-arming every frame covers cart reloads. */
            p8p_runtime_set_profile_hook(runtime, runtime_profile_event,
                                         &runtime_profile);
            if (logical > (unsigned)target_fps)
                logical = (unsigned)target_fps;
            sample.target_fps = target_fps;
            sample.logical_fps = logical;
            sample.visible_fps = render_divisor > 1 ?
                (logical + (unsigned)render_divisor - 1u) / (unsigned)render_divisor :
                logical;
            sample.divisor = render_divisor;
            sample.update_us = runtime_profile.average_update_us;
            sample.draw_us = runtime_profile.average_draw_us;
            sample.audio_us = average_audio_us;
            sample.present_us = average_present_us;
            sample.period_us = average_period_us;
            p8p_perf_log_tick(now, &sample);
        }
#endif
        if (!menu_open && diagnostics_visible && average_period_us &&
            present_required) {
            unsigned logical_fps = 1000000u / average_period_us;
            unsigned visible_fps;
            if (logical_fps > (unsigned)target_fps)
                logical_fps = (unsigned)target_fps;
            visible_fps = logical_fps;
            if (running && render_divisor > 1)
                visible_fps = (visible_fps + (unsigned)render_divisor - 1u) /
                              (unsigned)render_divisor;
            if (present_palette) {
                for (int pixel = 0; pixel < P8P_SCREEN_WIDTH * P8P_SCREEN_HEIGHT;
                     ++pixel)
                    framebuffer[pixel] =
                        present_palette[present_framebuffer[pixel] & 15];
            } else if (present_framebuffer != framebuffer) {
                memcpy(framebuffer, present_framebuffer,
                       P8P_SCREEN_WIDTH * P8P_SCREEN_HEIGHT);
            }
            present_framebuffer = framebuffer;
            present_palette = NULL;
            p8p_runtime_api_profile_t api_profile;
            p8p_runtime_get_api_profile(runtime, &api_profile);
            draw_profile(framebuffer, logical_fps, visible_fps,
                         runtime_profile.average_update_us,
                         runtime_profile.average_draw_us,
                         average_audio_us, average_present_us,
                         (unsigned)render_divisor, average_instructions,
                         average_draw_runtime_us, &api_profile);
        }
        /* The notice's time starts when it is first shown, so an open
         * menu doesn't use it up. */
        if (g_state_notice && !menu_open && !g_state_notice_until_us)
            g_state_notice_until_us =
                (p8p_platform_time_us() + STATE_NOTICE_US) | 1u;
        if (g_state_notice && g_state_notice_until_us &&
            (int32_t)(g_state_notice_until_us - p8p_platform_time_us()) <= 0)
            g_state_notice = NULL;
        if (g_state_notice && !menu_open) {
            if (present_palette) {
                for (int pixel = 0; pixel < P8P_SCREEN_WIDTH * P8P_SCREEN_HEIGHT;
                     ++pixel)
                    framebuffer[pixel] =
                        present_palette[present_framebuffer[pixel] & 15];
            } else if (present_framebuffer != framebuffer) {
                memcpy(framebuffer, present_framebuffer,
                       P8P_SCREEN_WIDTH * P8P_SCREEN_HEIGHT);
            }
            present_framebuffer = framebuffer;
            present_palette = NULL;
            present_required = 1;
            draw_state_notice(framebuffer);
        }
        if (running) {
            uint32_t audio_start_us = p8p_platform_time_us();
            p8p_platform_audio_pump(runtime);
            average_audio_us = smooth_time(
                average_audio_us, p8p_platform_time_us() - audio_start_us);
            input_latch_poll(&input_latch, 0);
        }
        if (present_required) {
            uint32_t present_start_us = p8p_platform_time_us();
            p8p_platform_present(present_framebuffer, present_palette);
            average_present_us = smooth_time(
                average_present_us,
                p8p_platform_time_us() - present_start_us);
            input_latch_poll(&input_latch, 0);
        }

        /*
         * Pace logical frames directly.  The previous 60 Hz tick scheduler
         * always inserted an extra duplicate-vsync pass for 30 Hz carts.
         * Once a cart missed its budget that made an already-slow frame wait
         * yet another refresh.  A deadline scheduler sleeps only while the
         * emulator is ahead and immediately continues when it is behind.
         */
        uint32_t frame_period_us = target_fps == 30 ? 33333u : 16667u;
        uint32_t now_us = p8p_platform_time_us();
        next_frame_us += frame_period_us;
        int32_t remaining_us = (int32_t)(next_frame_us - now_us);
        if (remaining_us > 0)
            sleep_while_polling(&input_latch, (uint32_t)remaining_us);
        else if (remaining_us < -(int32_t)(frame_period_us * 4u))
            /* Keep a bounded amount of lateness so cheap update-only frames
             * can repay one expensive rendered frame.  Resetting the deadline
             * after every single overrun defeated render skipping: Celeste 2
             * had a 44 ms draw frame followed by an 18 ms update frame (62 ms
             * per two 30 Hz ticks, within budget), yet the reset made the
             * cheap frame wait a fresh 33 ms and reduced the game to ~23 FPS.
             * Drop the debt only when a cart is over four complete frames
             * behind, preventing an unrecoverable catch-up spiral. */
            next_frame_us = now_us;
        previous_physical = physical;
    }
}
