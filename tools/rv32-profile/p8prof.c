/* QEMU TCG plugin for profile.sh: counts the instructions executed between
 * the first two calls of sim_marker() and simulates an instruction
 * cache over them, exactly as icsim.c does over a "-d in_asm,exec" log, but
 * without logging the warm-up frames (minutes instead of seconds).
 *   -plugin p8prof.so,marker=HEX,lo=HEX,hi=HEX,syms=FILE,out=FILE
 *           [,icache=KB]  cache size, default 32 (os20: 32 KB, 2-way)
 *           [,plo=HEX,phi=HEX,pcnt=FILE]  per-address counts in [plo, phi)
 *           [,btb=SETS,gshare=BYTES,hist=BITS,ras=N]  branch predictor model
 *           (defaults 256, 1024, 12, 4: os20's BTB/GShare/RAS sizes)
 * Fetches inside [lo, hi) are BRAM and bypass the cache.  syms holds
 * "addr size name" lines sorted by address.  Output matches icsim.c. */
#include <glib.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

/* Control-transfer kinds of a TB's last instruction (QEMU ends a TB there). */
enum { K_NONE, K_COND, K_JAL, K_CALL, K_JALR, K_CALLR, K_RET };
typedef struct { uint32_t n; int marker; uint32_t *addr; int32_t *sym; int kind; uint32_t fall; } tb_t;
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

/* Branch predictor model, after VexiiRiscv's BtbPlugin (direct-mapped,
 * PC-indexed targets), GSharePlugin (2-bit counters indexed by PC ^ global
 * history) and a return-address stack.  Per instruction, not per fetch
 * word, and without the second issue lane: an approximation for comparing
 * code layouts, calibrated against the Pocket's hardware counters. */
static int btb_sets = 256, gshare_bytes = 1024, hist_bits = 12, ras_n = 4;
static uint32_t *btb_tag, *btb_target; static uint8_t *pht;
static uint32_t ghist, ras[64]; static int ras_top;
static uint64_t bp_branches, bp_cond, bp_cond_miss, bp_ind, bp_ind_miss, bp_ret, bp_ret_miss,
                bp_jal, bp_jal_miss;
static tb_t *bp_prev;

static void predict(tb_t *p, uint32_t next) {
    uint32_t pc = p->addr[p->n - 1];
    uint32_t set = (pc >> 1) & (btb_sets - 1);
    int hit = btb_tag[set] == pc;
    int taken = next != p->fall;
    ++bp_branches;
    switch (p->kind) {
    case K_COND: {
        uint32_t idx = ((pc >> 1) ^ ghist) & (gshare_bytes * 4 - 1);
        int guess = hit && pht[idx] >= 2;
        ++bp_cond;
        if (guess != taken || (taken && btb_target[set] != next)) ++bp_cond_miss;
        if (taken && pht[idx] < 3) ++pht[idx];
        if (!taken && pht[idx] > 0) --pht[idx];
        ghist = ((ghist << 1) | (uint32_t)taken) & ((1u << hist_bits) - 1);
        break;
    }
    case K_JAL: case K_CALL:
        ++bp_jal;
        if (!hit || btb_target[set] != next) ++bp_jal_miss;
        break;
    case K_JALR: case K_CALLR:
        ++bp_ind;
        if (!hit || btb_target[set] != next) ++bp_ind_miss;
        break;
    case K_RET: {
        uint32_t guess = ras_top > 0 ? ras[(ras_top - 1) % ras_n] : 0;
        ++bp_ret;
        if (guess != next) ++bp_ret_miss;
        if (ras_top > 0) --ras_top;
        break;
    }
    }
    if (p->kind == K_CALL || p->kind == K_CALLR) ras[(ras_top++) % ras_n] = p->fall;
    if (taken && p->kind != K_RET) { btb_tag[set] = pc; btb_target[set] = next; }
}

static void tb_exec(unsigned int vcpu, void *udata) {
    tb_t *t = udata;
    if (t->marker) { ++phase; return; }
    if (phase != 1) return;
    if (bp_prev && bp_prev->kind != K_NONE) predict(bp_prev, t->addr[0]);
    bp_prev = t;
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
    if (n) {  /* classify the TB's last instruction */
        struct qemu_plugin_insn *in = qemu_plugin_tb_get_insn(tb, n - 1);
        uint32_t w = 0; size_t len = qemu_plugin_insn_size(in);
        qemu_plugin_insn_data(in, &w, len < 4 ? len : 4);
        t->fall = t->addr[n - 1] + (uint32_t)len;
        if (len == 4) {
            uint32_t op = w & 0x7f, rd = (w >> 7) & 31, rs1 = (w >> 15) & 31;
            if (op == 0x63) t->kind = K_COND;
            else if (op == 0x6f) t->kind = rd == 1 ? K_CALL : K_JAL;
            else if (op == 0x67) t->kind = rd == 1 ? K_CALLR : (rd == 0 && rs1 == 1) ? K_RET : K_JALR;
        } else {
            uint32_t q = w & 3, f3 = (w >> 13) & 7, rs1 = (w >> 7) & 31, rs2 = (w >> 2) & 31;
            if (q == 1 && f3 == 5) t->kind = K_JAL;
            else if (q == 1 && f3 == 1) t->kind = K_CALL;
            else if (q == 1 && (f3 == 6 || f3 == 7)) t->kind = K_COND;
            else if (q == 2 && f3 == 4 && rs2 == 0 && rs1 != 0)
                t->kind = (w >> 12) & 1 ? K_CALLR : rs1 == 1 ? K_RET : K_JALR;
        }
    }
    qemu_plugin_register_vcpu_tb_exec_cb(tb, tb_exec, QEMU_PLUGIN_CB_NO_REGS, t);
}

static void at_exit(qemu_plugin_id_t id, void *p) {
    FILE *o = fopen(outpath, "w");
    if (!o) { perror(outpath); return; }
    fprintf(o, "fetches %" PRIu64 " (bram %" PRIu64 ") line-changes %" PRIu64 "\n", fetch, bramfetch, lines);
    for (int c = 0; c < NCFG; ++c) fprintf(o, "%d-way misses %" PRIu64 "\n", ways[c], miss[c]);
    fprintf(o, "branch-model %" PRIu64 " transfers, %" PRIu64 " mispredicted (%.1f%%): "
            "conditional %" PRIu64 "/%" PRIu64 ", indirect %" PRIu64 "/%" PRIu64
            ", return %" PRIu64 "/%" PRIu64 ", direct %" PRIu64 "/%" PRIu64 "\n",
            bp_branches, bp_cond_miss + bp_ind_miss + bp_ret_miss + bp_jal_miss,
            bp_branches ? 100.0 * (bp_cond_miss + bp_ind_miss + bp_ret_miss + bp_jal_miss) / bp_branches : 0.0,
            bp_cond_miss, bp_cond, bp_ind_miss, bp_ind, bp_ret_miss, bp_ret, bp_jal_miss, bp_jal);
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
        else if (!strcmp(argv[i], "btb")) btb_sets = atoi(v);
        else if (!strcmp(argv[i], "gshare")) gshare_bytes = atoi(v);
        else if (!strcmp(argv[i], "hist")) hist_bits = atoi(v);
        else if (!strcmp(argv[i], "ras")) ras_n = atoi(v);
    }
    if (nlines < 4 || nlines > MAXLINES) { fprintf(stderr, "p8prof: bad icache size\n"); return -1; }
    if (pcntpath && phi > plo) pcnt = calloc((phi - plo) / 2 + 1, 8);
    if (btb_sets < 1 || (btb_sets & (btb_sets - 1)) || gshare_bytes < 1 ||
        (gshare_bytes & (gshare_bytes - 1)) || ras_n < 1 || ras_n > 64 || hist_bits > 24) {
        fprintf(stderr, "p8prof: bad predictor sizes\n"); return -1;
    }
    btb_tag = calloc(btb_sets, 4); btb_target = calloc(btb_sets, 4);
    pht = malloc(gshare_bytes * 4); memset(pht, 1, gshare_bytes * 4);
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
