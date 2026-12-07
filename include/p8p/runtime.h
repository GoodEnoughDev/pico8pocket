#ifndef P8P_RUNTIME_H
#define P8P_RUNTIME_H

#include "p8p/cart.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct p8p_runtime p8p_runtime_t;
typedef void (*p8p_runtime_service_fn)(void *userdata);
typedef enum p8p_runtime_profile_event {
    P8P_PROFILE_UPDATE_BEGIN,
    P8P_PROFILE_UPDATE_END,
    P8P_PROFILE_DRAW_BEGIN,
    P8P_PROFILE_DRAW_END
} p8p_runtime_profile_event_t;
typedef void (*p8p_runtime_profile_fn)(
    void *userdata, p8p_runtime_profile_event_t event);
typedef enum p8p_runtime_api_category {
    P8P_API_SPRITE,
    P8P_API_GRAPHICS,
    P8P_API_MEMORY,
    P8P_API_DRAW_STATE,
    P8P_API_TEXT,
    P8P_API_INPUT,
    P8P_API_HELPER,
    P8P_API_CATEGORY_COUNT
} p8p_runtime_api_category_t;
typedef struct p8p_runtime_api_profile {
    uint32_t calls[P8P_API_CATEGORY_COUNT];
} p8p_runtime_api_profile_t;
typedef int (*p8p_runtime_cartdata_load_fn)(void *userdata, const char *id,
                                            uint8_t *data, size_t size);
typedef int (*p8p_runtime_cartdata_save_fn)(void *userdata, const char *id,
                                            const uint8_t *data, size_t size);

p8p_runtime_t *p8p_runtime_create(void);
void p8p_runtime_destroy(p8p_runtime_t *runtime);
int p8p_runtime_load(p8p_runtime_t *runtime, const p8p_cart_t *cart);
/* Context strings are copied; requests are serviced by the host outside Lua. */
int p8p_runtime_load_context(p8p_runtime_t *runtime, const p8p_cart_t *cart,
                              const char *params, const char *breadcrumb);
void p8p_runtime_set_cart_features(p8p_runtime_t *runtime, uint32_t features);
typedef enum p8p_runtime_cart_request_kind {
    P8P_RUNTIME_CART_REQUEST_LOAD,
    P8P_RUNTIME_CART_REQUEST_BACK
} p8p_runtime_cart_request_kind_t;
typedef struct p8p_runtime_cart_request {
    p8p_runtime_cart_request_kind_t kind;
    char id[64];
    char breadcrumb[64];
    char params[256];
} p8p_runtime_cart_request_t;
const p8p_runtime_cart_request_t *p8p_runtime_cart_request(
    p8p_runtime_t *runtime);
/* Acknowledges the request; the retired cart remains halted until a load. */
void p8p_runtime_clear_cart_request(p8p_runtime_t *runtime);
const char *p8p_runtime_breadcrumb(p8p_runtime_t *runtime);
const char *p8p_runtime_parameters(p8p_runtime_t *runtime);
int p8p_runtime_request_back(p8p_runtime_t *runtime);
/* A registered incompatible revision was rejected before its Lua ran. */
#define P8P_RUNTIME_INCOMPATIBLE_CART (-5)
int p8p_runtime_step(p8p_runtime_t *runtime, uint8_t buttons);
int p8p_runtime_step_with_draw(p8p_runtime_t *runtime, uint8_t buttons,
                               int draw_frame);
void p8p_runtime_set_live_buttons(p8p_runtime_t *runtime, uint8_t buttons);
void p8p_runtime_set_service_hook(p8p_runtime_t *runtime,
                                  p8p_runtime_service_fn callback,
                                  void *userdata);
void p8p_runtime_set_profile_hook(p8p_runtime_t *runtime,
                                  p8p_runtime_profile_fn callback,
                                  void *userdata);
void p8p_runtime_get_api_profile(const p8p_runtime_t *runtime,
                                 p8p_runtime_api_profile_t *profile);
void p8p_runtime_set_cartdata_hooks(p8p_runtime_t *runtime,
                                    p8p_runtime_cartdata_load_fn load,
                                    p8p_runtime_cartdata_save_fn save,
                                    void *userdata);
void p8p_runtime_flush_cartdata(p8p_runtime_t *runtime);
const uint8_t *p8p_runtime_framebuffer(p8p_runtime_t *runtime);
/* The image to show: the framebuffer after the 0x5f2c screen transformation. */
const uint8_t *p8p_runtime_display_framebuffer(p8p_runtime_t *runtime);
const uint8_t *p8p_runtime_screen_palette(p8p_runtime_t *runtime);
void p8p_runtime_audio_render(p8p_runtime_t *runtime, int16_t *stereo,
                              size_t frames);
void p8p_runtime_audio_skip(p8p_runtime_t *runtime, size_t frames);
/* Sound on the PICO-8 bitstream's audio coprocessor (audio_coproc.h): the
 * platform hands over the opened coprocessor, or NULL for the CPU synth.
 * With it, p8p_runtime_audio_sync replaces render/skip once per pass. */
struct p8p_coproc;
void p8p_runtime_set_audio_coproc(struct p8p_coproc *coproc);
int p8p_runtime_audio_uses_coproc(void);
void p8p_runtime_audio_sync(p8p_runtime_t *runtime);
int p8p_runtime_save_state(p8p_runtime_t *runtime, void **data, size_t *size);
int p8p_runtime_load_state(p8p_runtime_t *runtime, const void *data,
                           size_t size);
int p8p_runtime_target_fps(const p8p_runtime_t *runtime);
/* Replaces the default font's O (P8SCII 142) and X (151) button glyphs in
 * print(), so carts' prompts show the buttons they are mapped to.  Each is a
 * Pocket glyph (p8p/pocket_glyphs.h): seven rows, bit n is column n,
 * drawn one pixel left of and above the character cell so it centres on the
 * 7x5 glyph it replaces.  Kept by pointer; NULL keeps PICO-8's own glyph.
 * Custom fonts are left alone. */
void p8p_runtime_set_button_glyphs(p8p_runtime_t *runtime,
                                   const uint16_t *o_rows,
                                   const uint16_t *x_rows);
/* Pause-menu entries added by the cart with menuitem(), slots 1-5.  Returns
 * NULL for an empty slot.  The label is printable ASCII, at most 16 chars. */
const char *p8p_runtime_menu_item(const p8p_runtime_t *runtime, int slot);
/* Returns 1 once after the cart asked for the pause menu: a pause-button
 * press it did not suppress through 0x5f30, or extcmd("pause"). */
int p8p_runtime_take_pause_request(p8p_runtime_t *runtime);
/* Runs a menu entry's callback with PICO-8's button bitfield (1 left,
 * 2 right, 112 for O/X).  Returns 1 to keep the menu open, 0 to close it,
 * or -1 if the callback raised an error (see p8p_runtime_error). */
int p8p_runtime_menu_select(p8p_runtime_t *runtime, int slot, int buttons);
const char *p8p_runtime_error(const p8p_runtime_t *runtime);
#ifdef P8P_RUNTIME_DEBUG
int p8p_runtime_debug_eval_int(p8p_runtime_t *runtime,
                               const char *expression, int *value);
#endif

#ifdef __cplusplus
}
#endif

#endif
