#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
extern char __tls_base[];
extern void _set_tls(void *);
extern void __libc_init_array(void);
extern int main(void);
#ifndef P8P_VEXII_SIM
static long sys3(long n, long a, long b, long c) { register long a0 asm("a0") = a, a1 asm("a1") = b, a2 asm("a2") = c, a7 asm("a7") = n; asm volatile("ecall" : "+r"(a0) : "r"(a1), "r"(a2), "r"(a7) : "memory"); return a0; }
#endif
#ifdef P8P_VEXII_SIM
/* VexiiRiscv's Verilator test bench (vexii-sim.sh): its memory map puts
 * RAM at 0x80000000 and its peripheral emulator (console) at 0x10000000;
 * the run ends when the CPU reaches 'pass' (or 'fail' on a trap). */
#define VEXII_PUTC (*(volatile unsigned *)0x10000000)
/* Writing 0x10000090 ends the run (a case added to the test bench copy's
 * PeripheralEmulator, so it can run without its slow commit probe);
 * 0x10000080 is its failure address. */
__attribute__((noinline, used)) void pass(void) { *(volatile unsigned *)0x10000090 = 0; for (;;) {} }
__attribute__((noinline, used)) void fail(void) { *(volatile unsigned *)0x10000080 = 0; for (;;) {} }
static void put_str(const char *s) { while (*s) VEXII_PUTC = (unsigned char)*s++; }
static void put_hex(unsigned v) { for (int i = 28; i >= 0; i -= 4) VEXII_PUTC = "0123456789abcdef"[(v >> i) & 15]; }
__attribute__((aligned(4), used)) static void trap(void) {
    unsigned cause, epc, tval;
    asm volatile("csrr %0, mcause; csrr %1, mepc; csrr %2, mtval" : "=r"(cause), "=r"(epc), "=r"(tval));
    put_str("\ntrap mcause="); put_hex(cause); put_str(" mepc="); put_hex(epc);
    put_str(" mtval="); put_hex(tval); put_str("\n");
    fail();
}
long sys3(long n, long a, long b, long c) { (void)n; (void)a; (void)b; (void)c; return -1; }
void _exit(int c) { (void)c; pass(); for (;;) {} }
static int out_putc(char c, FILE *f) { (void)f; VEXII_PUTC = (unsigned char)c; return (unsigned char)c; }
#else
void _exit(int c) { sys3(93, c, 0, 0); for (;;) {} }
static int out_putc(char c, FILE *f) { (void)f; sys3(64, 1, (long)&c, 1); return (unsigned char)c; }
#endif
static FILE out = FDEV_SETUP_STREAM(out_putc, NULL, NULL, _FDEV_SETUP_WRITE);
FILE *const stdout = &out; FILE *const stderr = &out; FILE *const stdin = &out;
extern char __bss_start[]; extern char sim_stack[];
void start_c(void) {
#ifdef P8P_VEXII_SIM
    asm volatile("csrw mtvec, %0" :: "r"(trap));
    /* Enable the FPU (mstatus.FS = initial). */
    asm volatile("li t0, 0x2000; csrs mstatus, t0" ::: "t0");
    /* The test bench loads each segment at its virtual address, so .data is
     * already in place (copying from its load address would clobber it). */
#endif
    for (volatile char *b = __bss_start; b < sim_stack; ++b) *b = 0; _set_tls(__tls_base); __libc_init_array(); exit(main());
}
__attribute__((naked, section(".text.init.enter"))) void _start(void) {
  asm volatile(".option push\n.option norelax\nla gp, __global_pointer$\n.option pop\nla sp, sim_stack_top\ncall start_c");
}
#include <sys/time.h>
int gettimeofday(struct timeval *t, void *z) { (void)z; if (t) { t->tv_sec = 0; t->tv_usec = 0; } return 0; }
int open(const char *p, int f, ...) { (void)p; (void)f; return -1; }
int close(int fd) { (void)fd; return -1; }
long read(int fd, void *b, unsigned long n) { (void)fd; (void)b; (void)n; return 0; }
#ifdef P8P_VEXII_SIM
long write(int fd, const void *b, unsigned long n) { (void)fd; for (unsigned long i = 0; i < n; ++i) VEXII_PUTC = ((const unsigned char *)b)[i]; return (long)n; }
#else
long write(int fd, const void *b, unsigned long n) { return sys3(64, fd, (long)b, (long)n); }
#endif
long lseek(int fd, long o, int w) { (void)fd; (void)o; (void)w; return -1; }
int unlink(const char *p) { (void)p; return -1; }

#ifdef P8P_VEXII_SIM
/* Heap: the rest of RAM after the image (not zeroed: zeroing it would take
 * the simulator minutes). */
extern char __heap_start[], __heap_end[];
static unsigned long sim_heap_used;
void *sbrk(ptrdiff_t n) {
    if (n < 0 || sim_heap_used + (unsigned long)n > (unsigned long)(__heap_end - __heap_start)) return (void *)-1;
    void *p = __heap_start + sim_heap_used; sim_heap_used += (unsigned long)n; return p;
}
#else
static char sim_heap[96 << 20] __attribute__((aligned(16)));
static unsigned long sim_heap_used;
void *sbrk(ptrdiff_t n) {
    if (n < 0 || sim_heap_used + (unsigned long)n > sizeof sim_heap) return (void *)-1;
    void *p = sim_heap + sim_heap_used; sim_heap_used += (unsigned long)n; return p;
}
#endif
extern char sim_stack[]; char sim_stack[1 << 20] __attribute__((aligned(16)));
asm(".globl sim_stack_top\n.set sim_stack_top, sim_stack + (1 << 20)");
