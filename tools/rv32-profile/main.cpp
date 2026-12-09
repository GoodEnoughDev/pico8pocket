// Runs a cart under QEMU for the RV32 profiler (see profile.sh).  Frames
// between the two sim_marker() calls are the ones measured.
#include "p8p/cart.h"
#include "p8p/runtime.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "cart_data.h"
#ifdef P8P_STATE_IN
#include "state_data.h"  // STATE_IN=file: start from a saved state
#endif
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

#ifdef P8P_STATE_OUT
// STATE_OUT=file: write a save state after the warm-up frames (Linux
// syscalls under qemu-riscv32: openat, write, close).
static long sys4(long n, long a, long b, long c, long d) {
    register long a0 asm("a0") = a, a1 asm("a1") = b, a2 asm("a2") = c,
                  a3 asm("a3") = d, a7 asm("a7") = n;
    asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a3), "r"(a7) : "memory");
    return a0;
}
static void write_state(p8p_runtime_t *rt) {
    void *data = 0; size_t size = 0;
    if (p8p_runtime_save_state(rt, &data, &size) != 0) { puts(p8p_runtime_error(rt)); return; }
    long fd = sys4(56, -100, (long)P8P_STATE_OUT, 0x241, 0644);  // O_WRONLY|O_CREAT|O_TRUNC
    if (fd < 0) { puts("state file open failed"); return; }
    for (size_t done = 0; done < size;) {
        long n = sys4(64, fd, (long)((const char *)data + done), (long)(size - done), 0);
        if (n <= 0) { puts("state file write failed"); break; }
        done += (size_t)n;
    }
    sys4(57, fd, 0, 0, 0);
    printf("state saved: %lu bytes\n", (unsigned long)size);
    free(data);
}
#endif

#ifdef P8P_VEXII_SIM
// Hardware counters of the simulated CPU, as pico8pocket's perf log reads
// them on the Pocket (src/app/perf_log.c): cycles, instructions, then
// mhpmcounter3..10 = branches, mispredictions, front/back-end stall cycles,
// I-cache misses and wait cycles, D-cache load misses and wait cycles.
#define CSR_READ(n) ({ uint32_t v_; asm volatile("csrr %0, " #n : "=r"(v_)); v_; })
#define CSR_WRITE(n, v) asm volatile("csrw " #n ", %0" :: "r"(v))
static uint32_t counters_at[10];
static void read_counters(uint32_t c[10]) {
    c[0] = CSR_READ(0xB00); c[1] = CSR_READ(0xB02); c[2] = CSR_READ(0xB03);
    c[3] = CSR_READ(0xB04); c[4] = CSR_READ(0xB05); c[5] = CSR_READ(0xB06);
    c[6] = CSR_READ(0xB07); c[7] = CSR_READ(0xB08); c[8] = CSR_READ(0xB09);
    c[9] = CSR_READ(0xB0A);
}
static void setup_counters() {
    CSR_WRITE(0x323, 0x01u); CSR_WRITE(0x324, 0x02u); CSR_WRITE(0x325, 0x04u);
    CSR_WRITE(0x326, 0x05u); CSR_WRITE(0x327, 0x11u); CSR_WRITE(0x328, 0x12u);
    CSR_WRITE(0x329, 0x19u); CSR_WRITE(0x32A, 0x1Au); CSR_WRITE(0x320, 0u);
}
#endif

extern "C" __attribute__((noinline)) void sim_marker(int phase) {
    static volatile int marker_phase;
    marker_phase = phase;
    asm volatile("" ::: "memory");
#ifdef P8P_VEXII_SIM
    if (phase == 1) { read_counters(counters_at); return; }
    uint32_t now[10];
    read_counters(now);
    static const char *const names[10] = {
        "cycles", "instructions", "branches", "branch_misses", "frontend_stall_cycles",
        "backend_stall_cycles", "icache_misses", "icache_wait_cycles",
        "dcache_load_misses", "dcache_wait_cycles"};
    for (int j = 0; j < 10; ++j)
        printf("counter %s %lu\n", names[j], (unsigned long)((now[j] - counters_at[j]) / FRAMES));
#endif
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
#ifdef P8P_VEXII_SIM
    setup_counters();
#endif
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
#ifdef P8P_STATE_IN
    if (int rc = p8p_runtime_load_state(rt, state_data, state_data_len)) {
        printf("state load failed (%d): %s\n", rc, p8p_runtime_error(rt));
        return 5;
    }
    puts("state loaded");
#endif
#ifdef P8P_EXPERIMENT
    install_experiment(rt);
#endif
    for (int f = 0; f < WARM; ++f) step(rt);
#ifdef P8P_STATE_OUT
    write_state(rt);
#endif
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
