/* The few C library calls audio.c makes, for the bare-metal coprocessor.
 * calloc is a bump allocator: the synth allocates once at start and never
 * frees.  It keeps P8P_COPROC_STACK bytes below the stack top free. */
#include <stddef.h>
#include <stdint.h>

#define P8P_COPROC_STACK 2048

extern char __heap_start[], __stack_top[];
static char *heap = __heap_start;

void *memset(void *d, int c, size_t n) {
    char *p = d;
    while (n--) *p++ = (char)c;
    return d;
}

void *memcpy(void *d, const void *s, size_t n) {
    char *p = d;
    const char *q = s;
    while (n--) *p++ = *q++;
    return d;
}

void *calloc(size_t n, size_t s) {
    size_t bytes = (n * s + 7) & ~(size_t)7;
    if (bytes > (size_t)(__stack_top - P8P_COPROC_STACK - heap))
        return NULL;
    char *p = heap;
    heap += bytes;
    return memset(p, 0, bytes);
}

void free(void *p) { (void)p; }

int abs(int x) { return x < 0 ? -x : x; }
