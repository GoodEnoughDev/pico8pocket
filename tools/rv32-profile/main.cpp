// Runs a cart under QEMU for the RV32 profiler (see profile.sh).  Frames
// between the two sim_marker() calls are the ones measured.
#include "p8p/cart.h"
#include "p8p/runtime.h"
#include <stdio.h>
#include <string.h>
#include "cart_data.h"
#ifdef P8P_EXPERIMENT
#include <lua.h>
#include <lauxlib.h>
#include <fix32.h>
#include "../../src/runtime/runtime_internal.h"
#define P8P_STR2(x) #x
#define P8P_STR(x) P8P_STR2(x)
#include P8P_STR(P8P_EXPERIMENT)
#endif

// Native code (vm_native.cpp) lives in the heap, which the ELF maps without
// execute permission: mprotect it (Linux syscall 226 under qemu-riscv32).
// QEMU keeps translated code coherent with stores itself.
extern "C" void p8p_platform_code_written(void *code, size_t size) {
    unsigned long start = (unsigned long)code & ~4095ul;
    unsigned long end = ((unsigned long)code + size + 4095ul) & ~4095ul;
    register long a0 asm("a0") = (long)start;
    register long a1 asm("a1") = (long)(end - start);
    register long a2 asm("a2") = 7;  // PROT_READ | PROT_WRITE | PROT_EXEC
    register long a7 asm("a7") = 226;
    asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory");
}

extern "C" __attribute__((noinline)) void sim_marker(int phase) {
    static volatile int marker_phase;
    marker_phase = phase;
    asm volatile("" ::: "memory");
}

#ifdef P8P_OPHIST
#include "lopcodes.h"
#include "lobject.h"
struct p8p_protocount { const Proto *p; unsigned long n; };
extern struct p8p_protocount p8p_protohist[4096];
static unsigned long proto0[4096];
extern unsigned long p8p_ophist[NUM_OPCODES];
extern unsigned long p8p_oppair[NUM_OPCODES][NUM_OPCODES];
static unsigned long hist0[NUM_OPCODES], pair0[NUM_OPCODES][NUM_OPCODES];
#endif

#ifdef P8P_PROFILE_AUDIO
// 48 kHz stereo at 30 fps, as the Pocket platform renders it each frame.
static int16_t audio_buffer[1600 * 2];
static void step(p8p_runtime_t *rt) {
    p8p_runtime_step(rt, 0);
    p8p_runtime_audio_render(rt, audio_buffer, 1600);
}
#else
static void step(p8p_runtime_t *rt) { p8p_runtime_step(rt, 0); }
#endif

int main() {
    p8p_cart_t cart = {};
    int failed = memcmp(cart_data, "\x89PNG", 4) == 0 ?
        p8p_cart_load_png_memory(cart_data, cart_data_len, &cart) :
        p8p_cart_load_text_memory(cart_data, cart_data_len, &cart);
    if (failed) { puts("cart load failed"); return 2; }
    p8p_runtime_t *rt = p8p_runtime_create();
    if (p8p_runtime_load(rt, &cart)) { puts(p8p_runtime_error(rt)); return 3; }
    int value = 0;
    if (SETUP[0] && p8p_runtime_debug_eval_int(rt, SETUP, &value)) {
        puts("setup expression failed");
        return 4;
    }
    if (SETUP[0]) printf("setup returned %d\n", value);
#ifdef P8P_EXPERIMENT
    install_experiment(rt);
#endif
    for (int f = 0; f < WARM; ++f) step(rt);
    sim_marker(1);
#ifdef P8P_OPHIST
    memcpy(hist0, p8p_ophist, sizeof hist0);
    memcpy(pair0, p8p_oppair, sizeof pair0);
    for (int i = 0; i < 4096; ++i) proto0[i] = p8p_protohist[i].n;
#endif
    for (int f = 0; f < FRAMES; ++f) step(rt);
    sim_marker(2);
    // Framebuffer hash, to check that a VM change leaves output unchanged.
    const uint8_t *fb = p8p_runtime_framebuffer(rt);
    uint32_t hash = 2166136261u;
    for (int i = 0; i < 128 * 128; ++i) hash = (hash ^ fb[i]) * 16777619u;
    printf("framebuffer %08lx\n", (unsigned long)hash);
#ifdef P8P_OPHIST
    for (int a = 0; a < NUM_OPCODES; ++a) {
        unsigned long n = p8p_ophist[a] - hist0[a];
        if (n) printf("op %s %lu\n", luaP_opnames[a], n / FRAMES);
        for (int b = 0; b < NUM_OPCODES; ++b) {
            unsigned long m = p8p_oppair[a][b] - pair0[a][b];
            if (m) printf("pair %s %s %lu\n", luaP_opnames[a], luaP_opnames[b], m / FRAMES);
        }
    }
    // Opcodes per frame by function, with its lines in the cart's Lua.
    for (int i = 0; i < 4096; ++i) {
        const Proto *p = p8p_protohist[i].p;
        unsigned long n = p ? p8p_protohist[i].n - proto0[i] : 0;
        if (n >= FRAMES)
            printf("func %lu lines %d-%d\n", n / FRAMES, p->linedefined, p->lastlinedefined);
    }
#endif
    puts("done");
    return 0;
}
