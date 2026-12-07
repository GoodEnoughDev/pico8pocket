/* QEMU TCG plugin for profile.sh: counts the instructions executed between
 * the first two calls of sim_marker() and simulates an instruction
 * cache over them, exactly as icsim.c does over a "-d in_asm,exec" log, but
 * without logging the warm-up frames (minutes instead of seconds).
 *   -plugin p8prof.so,marker=HEX,lo=HEX,hi=HEX,syms=FILE,out=FILE
 *           [,icache=KB]  cache size, default 32 (os20: 32 KB, 2-way)
 *           [,plo=HEX,phi=HEX,pcnt=FILE]  per-address counts in [plo, phi)
 * Fetches inside [lo, hi) are BRAM and bypass the cache.  syms holds
 * "addr size name" lines sorted by address.  Output matches icsim.c. */
#include <glib.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

typedef struct { uint32_t n; int marker; uint32_t *addr; int32_t *sym; } tb_t;
#define NCFG 3
static const int ways[NCFG] = {1, 2, 4};
#define MAXLINES 2048  /* up to 128 KB of 64-byte lines */
static uint32_t tag[NCFG][MAXLINES][4], age[NCFG][MAXLINES][4];
static int nlines = 512;  /* os20: 32 KB I$, 2-way */
static uint64_t miss[NCFG], tick, fetch, bramfetch, lines;
static uint32_t lastline = ~0u, marker, blo, bhi;
static int phase;
static uint32_t nsym;
static struct { uint32_t a, s; char name[96]; uint64_t miss2, fetch; } *sym;
static char *outpath, *pcntpath;
static uint32_t plo, phi; static uint64_t *pcnt;

static int symof(uint32_t a) {
    int lo = 0, hi = (int)nsym - 1, r = -1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (sym[m].a <= a) { r = m; lo = m + 1; } else hi = m - 1; }
    return r >= 0 && a < sym[r].a + sym[r].s ? r : -1;
}

static void tb_exec(unsigned int vcpu, void *udata) {
    tb_t *t = udata;
    if (t->marker) { ++phase; return; }
    if (phase != 1) return;
    for (uint32_t k = 0; k < t->n; ++k) {
        uint32_t a = t->addr[k]; int si = t->sym[k]; ++fetch;
        if (si >= 0) sym[si].fetch++;
        if (pcnt && a >= plo && a < phi) pcnt[(a - plo) >> 1]++;
        if (a >= blo && a < bhi) { ++bramfetch; lastline = ~0u; continue; }
        uint32_t ln = a >> 6; if (ln == lastline) continue; lastline = ln; ++lines; ++tick;
        for (int c = 0; c < NCFG; ++c) {
            int nsets = nlines / ways[c]; uint32_t set = ln % nsets; int hit = -1, victim = 0;
            for (int w = 0; w < ways[c]; ++w) {
                if (tag[c][set][w] == ln + 1) hit = w;
                if (age[c][set][w] < age[c][set][victim]) victim = w;
            }
            if (hit >= 0) age[c][set][hit] = tick;
            else { ++miss[c]; tag[c][set][victim] = ln + 1; age[c][set][victim] = tick; if (c == 1 && si >= 0) sym[si].miss2++; }
        }
    }
}

static void tb_trans(qemu_plugin_id_t id, struct qemu_plugin_tb *tb) {
    size_t n = qemu_plugin_tb_n_insns(tb);
    tb_t *t = g_new0(tb_t, 1);
    t->n = n; t->addr = g_new(uint32_t, n); t->sym = g_new(int32_t, n);
    for (size_t k = 0; k < n; ++k) {
        uint32_t a = (uint32_t)qemu_plugin_insn_vaddr(qemu_plugin_tb_get_insn(tb, k));
        t->addr[k] = a; t->sym[k] = symof(a);
    }
    t->marker = n && t->addr[0] == marker;
    qemu_plugin_register_vcpu_tb_exec_cb(tb, tb_exec, QEMU_PLUGIN_CB_NO_REGS, t);
}

static void at_exit(qemu_plugin_id_t id, void *p) {
    FILE *o = fopen(outpath, "w");
    if (!o) { perror(outpath); return; }
    fprintf(o, "fetches %" PRIu64 " (bram %" PRIu64 ") line-changes %" PRIu64 "\n", fetch, bramfetch, lines);
    for (int c = 0; c < NCFG; ++c) fprintf(o, "%d-way misses %" PRIu64 "\n", ways[c], miss[c]);
    for (uint32_t i = 0; i < nsym; ++i)
        if (sym[i].fetch * 1000 > fetch)
            fprintf(o, "%10" PRIu64 " fetch %6u B %s\n", sym[i].fetch, sym[i].s, sym[i].name);
    fclose(o);
    if (pcnt) {
        FILE *c = fopen(pcntpath, "w");
        if (!c) { perror(pcntpath); return; }
        for (uint32_t a = plo; a < phi; a += 2)
            if (pcnt[(a - plo) >> 1]) fprintf(c, "%x %" PRIu64 "\n", a, pcnt[(a - plo) >> 1]);
        fclose(c);
    }
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info,
                                           int argc, char **argv) {
    const char *syms = NULL;
    for (int i = 0; i < argc; ++i) {
        char *v = strchr(argv[i], '='); if (!v) continue; *v++ = 0;
        if (!strcmp(argv[i], "marker")) marker = strtoul(v, 0, 16);
        else if (!strcmp(argv[i], "lo")) blo = strtoul(v, 0, 16);
        else if (!strcmp(argv[i], "hi")) bhi = strtoul(v, 0, 16);
        else if (!strcmp(argv[i], "syms")) syms = v;
        else if (!strcmp(argv[i], "out")) outpath = g_strdup(v);
        else if (!strcmp(argv[i], "icache")) nlines = atoi(v) * 1024 / 64;
        else if (!strcmp(argv[i], "plo")) plo = strtoul(v, 0, 16);
        else if (!strcmp(argv[i], "phi")) phi = strtoul(v, 0, 16);
        else if (!strcmp(argv[i], "pcnt")) pcntpath = g_strdup(v);
    }
    if (nlines < 4 || nlines > MAXLINES) { fprintf(stderr, "p8prof: bad icache size\n"); return -1; }
    if (pcntpath && phi > plo) pcnt = calloc((phi - plo) / 2 + 1, 8);
    if (!syms || !outpath) { fprintf(stderr, "p8prof: need syms= and out=\n"); return -1; }
    FILE *sf = fopen(syms, "r");
    if (!sf) { perror(syms); return -1; }
    sym = calloc(200000, sizeof *sym);
    while (nsym < 200000 && fscanf(sf, "%x %x %95s", &sym[nsym].a, &sym[nsym].s, sym[nsym].name) == 3) ++nsym;
    fclose(sf);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans);
    qemu_plugin_register_atexit_cb(id, at_exit, NULL);
    return 0;
}
