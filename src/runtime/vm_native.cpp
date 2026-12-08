// Native code for hot Lua functions, compiled on the device (RV32IM).
//
// A function the inliner has finished with (vm_inline.cpp) is translated
// instruction by instruction into machine code that works on the
// interpreter's own frame: registers stay in the Lua stack, the pc is
// written back before anything that may read it, and every instruction has
// an entry point.  So native code and the interpreter can hand a frame to
// each other at any instruction:
//
//   - luaV_execute enters native code whenever a frame (re)starts
//     (patches/z8lua-native.patch: call, return into a caller, resume);
//   - native code returns the pc of an instruction it leaves to the
//     interpreter: calls of Lua functions, returns, tail calls and a few
//     rare instructions.
//
// Simple instructions (moves, constants, number arithmetic and compares,
// tests, jumps, numeric and generic for loops, inliner guards) are
// compiled inline.  The rest call p8p_native_op in lvm.c, which runs the
// interpreter's own code for that one instruction; native code then
// continues without going through the dispatch loop.
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef P8P_INLINE_DEBUG
#include <stdio.h>
#endif
#include "lua.h"
#include "lfunc.h"
#include "lobject.h"
#include "lopcodes.h"
#include "lstate.h"
#include "ltable.h"

#ifdef P8P_NATIVE

// lvm.c (patches/z8lua-native.patch)
int p8p_native_op(lua_State *L, const Instruction *pc);
int p8p_native_call(lua_State *L, const Instruction *pc);
void p8p_native_tforcall(lua_State *L, const Instruction *pc);
void p8p_native_service(lua_State *L, const Instruction *pc);
void p8p_native_close(lua_State *L, int a);

// Platform: make freshly written code visible to instruction fetch.
extern "C" void p8p_platform_code_written(void *code, size_t size);

namespace {

static_assert(sizeof(TValue) == 8, "TValue layout");
const int kTT = offsetof(struct lua_TValue, tt_);  // tag word
const int kNumberTag = LUA_TNUMBER;
const int kBoolTag = LUA_TBOOLEAN;

enum Reg { ZERO = 0, RA_ = 1, SP = 2, T0 = 5, T1 = 6, T2 = 7, S0 = 8, S1 = 9,
           A0 = 10, A1 = 11, S2 = 18, S3 = 19, S4 = 20, S5 = 21, T3 = 28, T4 = 29,
           T5 = 30, T6 = 31 };
// S0 = L, S1 = base, S2 = k, S3 = closure, S4 = ci, S5 = f->code.

enum { BEQ = 0, BNE = 1, BLT = 4, BGE = 5, BLTU = 6, BGEU = 7 };

uint32_t enc_r(int f7, int rs2, int rs1, int f3, int rd, int op) {
    return (uint32_t)f7 << 25 | (uint32_t)rs2 << 20 | (uint32_t)rs1 << 15 |
           (uint32_t)f3 << 12 | (uint32_t)rd << 7 | (uint32_t)op;
}
uint32_t enc_i(int imm, int rs1, int f3, int rd, int op) {
    return ((uint32_t)imm & 0xfff) << 20 | (uint32_t)rs1 << 15 |
           (uint32_t)f3 << 12 | (uint32_t)rd << 7 | (uint32_t)op;
}
uint32_t enc_s(int imm, int rs2, int rs1, int f3, int op) {
    uint32_t u = (uint32_t)imm;
    return ((u >> 5) & 0x7f) << 25 | (uint32_t)rs2 << 20 | (uint32_t)rs1 << 15 |
           (uint32_t)f3 << 12 | (u & 0x1f) << 7 | (uint32_t)op;
}
uint32_t enc_b(int imm, int rs2, int rs1, int f3) {
    uint32_t u = (uint32_t)imm;
    return ((u >> 12) & 1) << 31 | ((u >> 5) & 0x3f) << 25 | (uint32_t)rs2 << 20 |
           (uint32_t)rs1 << 15 | (uint32_t)f3 << 12 | ((u >> 1) & 0xf) << 8 |
           ((u >> 11) & 1) << 7 | 0x63u;
}
uint32_t enc_j(int imm, int rd) {
    uint32_t u = (uint32_t)imm;
    return ((u >> 20) & 1) << 31 | ((u >> 1) & 0x3ff) << 21 | ((u >> 11) & 1) << 20 |
           ((u >> 12) & 0xff) << 12 | (uint32_t)rd << 7 | 0x6fu;
}

// A jal at pos to: an instruction's label (target >= 0), the epilogue
// (kExit), a TFORLOOP body (kTforloop - pc) or a helper stub (kStub - id).
struct Fixup { int pos; int target; int rd; };
const int kExit = -1, kTforloop = -2, kStub = -(1 << 20);

struct Emitter {
    uint32_t *w = nullptr;
    int n = 0, cap = 0;
    bool ok = true;
    Fixup *fix = nullptr;
    int nfix = 0, capfix = 0;

    void put(uint32_t x) {
        if (n == cap) {
            int c = cap ? cap * 2 : 1024;
            uint32_t *nw = (uint32_t *)realloc(w, sizeof(*w) * c);
            if (!nw) { ok = false; return; }
            w = nw; cap = c;
        }
        w[n++] = x;
    }
    void lw(int rd, int rs, int off) { put(enc_i(off, rs, 2, rd, 0x03)); }
    void lbu(int rd, int rs, int off) { put(enc_i(off, rs, 4, rd, 0x03)); }
    void sw(int rs2, int rs1, int off) { put(enc_s(off, rs2, rs1, 2, 0x23)); }
    void addi(int rd, int rs, int imm) { put(enc_i(imm, rs, 0, rd, 0x13)); }
    void mv(int rd, int rs) { addi(rd, rs, 0); }
    void add(int rd, int a, int b) { put(enc_r(0, b, a, 0, rd, 0x33)); }
    void sub(int rd, int a, int b) { put(enc_r(0x20, b, a, 0, rd, 0x33)); }
    void sll(int rd, int a, int b) { put(enc_r(0, b, a, 1, rd, 0x33)); }
    void jalr(int rd, int rs, int off) { put(enc_i(off, rs, 0, rd, 0x67)); }
    // Always two words, so code sizes are fixed.
    void li(int rd, uint32_t v) {
        uint32_t hi = (v + 0x800u) & 0xfffff000u;
        put(hi | (uint32_t)rd << 7 | 0x37u);
        addi(rd, rd, (int)(v - hi));
    }
    // Short forward branch over 'words' following words.
    void bskip(int f3, int rs1, int rs2, int words) {
        put(enc_b((words + 1) * 4, rs2, rs1, f3));
    }
    void jal_to(int target, int rd = ZERO) {
        if (nfix == capfix) {
            int c = capfix ? capfix * 2 : 256;
            Fixup *nf = (Fixup *)realloc(fix, sizeof(*fix) * c);
            if (!nf) { ok = false; return; }
            fix = nf; capfix = c;
        }
        fix[nfix++] = {n, target, rd};
        put(0);
    }
    // if (rs1 <f3> rs2) goto label
    void br(int f3, int rs1, int rs2, int target) {
        bskip(f3 ^ 1, rs1, rs2, 1);  // inverted condition skips the jal
        jal_to(target);
    }
    void call(void *fn) {
        li(T6, (uint32_t)(uintptr_t)fn);
        jalr(RA_, T6, 0);
    }
};

struct Compiler {
    Proto *f;
    Emitter e;
    int *label = nullptr;  // word offset of each instruction's code

    int reg(int r) const { return r * 8; }
    const Instruction *at(int pc) const { return f->code + pc; }

    void reload_base() { e.lw(S1, S4, offsetof(CallInfo, u.l.base)); }
    // rd = &code[pc], from S5 when it fits an immediate.
    void code_addr(int rd, int pc) {
        if (pc * 4 < 2048) e.addi(rd, S5, pc * 4);
        else e.li(rd, (uint32_t)(uintptr_t)at(pc));
    }
    // Helpers are called through stubs at the end of the code
    // ("mv a0, s0; li t6, fn; jr t6"), so a call site is three words.
    void *stubs[8];
    int nstubs = 0;
    int stub_id(void *fn) {
        for (int j = 0; j < nstubs; ++j) if (stubs[j] == fn) return j;
        stubs[nstubs] = fn;
        return nstubs++;
    }
    // a0 = L, a1 = &code[pc]; call fn; reload base.
    void helper(void *fn, int pc) {
        code_addr(A1, pc);
        e.jal_to(kStub - stub_id(fn), RA_);
        reload_base();
    }
    void exit_at(int pc) {
        code_addr(A0, pc);
        e.jal_to(kExit);
    }
    // Short forward branch over the code emitted until skip_end.
    int skip_begin(int f3, int rs1, int rs2) { e.put(0); pend_skip[0] = f3; pend_skip[1] = rs1; pend_skip[2] = rs2; return e.n - 1; }
    int pend_skip[3];
    void skip_end(int pos, int f3, int rs1, int rs2) {
        e.w[pos] = enc_b((e.n - pos) * 4, rs2, rs1, f3);
    }
    // servicepoint() of the instruction at pc (its interpreter pc is pc+1).
    void service(int pc) {
        e.lbu(T0, S0, offsetof(lua_State, hookmask));
        int pos = skip_begin(BEQ, T0, ZERO);
        helper((void *)p8p_native_service, pc + 1);
        skip_end(pos, BEQ, T0, ZERO);
    }
    void generic(int pc) { helper((void *)p8p_native_op, pc); }

    // Load a register or a number constant into (val, tag); false if the
    // operand is a non-number constant.
    bool load_rk(int x, int val, int tag, bool *isnum) {
        *isnum = false;
        if (ISK(x)) {
            const TValue *kv = &f->k[INDEXK(x)];
            if (!ttisnumber(kv)) return false;
            e.li(val, (uint32_t)nvalue(kv).bits());
            *isnum = true;
            return true;
        }
        e.lw(val, S1, reg(x));
        e.lw(tag, S1, reg(x) + kTT);
        return true;
    }

    void arith(int pc, Instruction i, bool is_add) {
        int b = GETARG_B(i), c = GETARG_C(i), a = GETARG_A(i);
        bool nb, nc;
        int start = e.n;
        if (!load_rk(b, T0, T1, &nb) || !load_rk(c, T2, T3, &nc)) {
            e.n = start;
            generic(pc);
            return;
        }
        e.addi(T4, ZERO, kNumberTag);
        // Tag checks branch to the slow path, which sits after the fast one.
        int checks[2], nchecks = 0;
        if (!nb) { checks[nchecks++] = e.n; e.put(0); }
        if (!nc) { checks[nchecks++] = e.n; e.put(0); }
        if (is_add) e.add(T0, T0, T2); else e.sub(T0, T0, T2);
        e.sw(T0, S1, reg(a));
        e.sw(T4, S1, reg(a) + kTT);
        e.jal_to(pc + 1);
        int slow = e.n;
        for (int j = 0; j < nchecks; ++j) {
            int tagreg = (j == 0 && !nb) ? T1 : T3;
            e.w[checks[j]] = enc_b((slow - checks[j]) * 4, T4, tagreg, BNE);
        }
        generic(pc);
    }

    // Pending short forward branches to a slow path: patched by slow_here().
    int pend[8], npend = 0;
    void to_slow(int f3, int rs1, int rs2) { pend[npend++] = e.n; e.put(enc_b(0, rs2, rs1, f3)); }
    void slow_here() {
        for (int j = 0; j < npend; ++j) {
            uint32_t w = e.w[pend[j]];
            int rs1 = (w >> 15) & 31, rs2 = (w >> 20) & 31, f3 = (w >> 12) & 7;
            e.w[pend[j]] = enc_b((e.n - pend[j]) * 4, rs2, rs1, f3);
        }
        npend = 0;
    }

    // icache_get() inline: the table value is in (t0 = Table*, t1 = tag); on a
    // hit, t4 = the node's value TValue.  Misses go to the slow path.
    void lookup_hint(int pc, int key) {
        const TValue *kv = &f->k[INDEXK(key)];
        e.li(T3, (uint32_t)ctb(LUA_TTABLE));
        to_slow(BNE, T1, T3);
        e.li(T2, (uint32_t)(uintptr_t)&f->icache[pc]);
        e.lw(T2, T2, 0);                                   // hint (byte offset)
        e.lbu(T3, T0, offsetof(Table, lsizenode));
        e.addi(T4, ZERO, (int)sizeof(Node));
        e.sll(T4, T4, T3);
        to_slow(BGEU, T2, T4);
        e.lw(T4, T0, offsetof(Table, node));
        e.add(T4, T4, T2);
        e.lw(T3, T4, offsetof(Node, i_key) + kTT);
        e.addi(T5, ZERO, ctb(LUA_TSHRSTR));
        to_slow(BNE, T3, T5);
        e.lw(T3, T4, offsetof(Node, i_key));
        e.li(T5, (uint32_t)(uintptr_t)gcvalue(kv));
        to_slow(BNE, T3, T5);
    }
    bool hint_key(int key) const {
        return f->icache && ISK(key) && ttisshrstring(&f->k[INDEXK(key)]);
    }
    // R(dest) := table[K(key)] on a hint hit.
    void get_fast(int pc, int key, int dest) {
        lookup_hint(pc, key);
        e.lw(T3, T4, offsetof(Node, i_val) + kTT);
        to_slow(BEQ, T3, ZERO);                            // nil: full lookup
        e.lw(T2, T4, offsetof(Node, i_val));
        e.sw(T2, S1, reg(dest));
        e.sw(T3, S1, reg(dest) + kTT);
        e.jal_to(pc + 1);
        slow_here();
        generic(pc);
    }
    void gettable(int pc, Instruction i) {
        int b = GETARG_B(i), c = GETARG_C(i);
        OpCode op = GET_OPCODE(i);
        if (op == OP_GETTABUP) b &= 0xff;
        if (!hint_key(c)) { generic(pc); return; }
        if (op == OP_GETTABUP) {
            e.lw(T2, S3, offsetof(LClosure, upvals) + 4 * b);
            e.lw(T2, T2, offsetof(UpVal, v));
            e.lw(T0, T2, 0);
            e.lw(T1, T2, kTT);
        } else {
            e.lw(T0, S1, reg(b));
            e.lw(T1, S1, reg(b) + kTT);
        }
        if (op == OP_SELF) {
            // R(A+1) := R(B) first, as the interpreter does.
            e.sw(T0, S1, reg(GETARG_A(i) + 1));
            e.sw(T1, S1, reg(GETARG_A(i) + 1) + kTT);
        }
        get_fast(pc, c, GETARG_A(i));
    }

    // EQ/LT/LE: inline for numbers and for comparisons with a constant whose
    // equality is identity (inliner guards, nil, booleans, short strings).
    void compare(int pc, Instruction i) {
        OpCode op = GET_OPCODE(i);
        int a = GETARG_A(i), b = GETARG_B(i), c = GETARG_C(i);
        int on_true = a ? pc + 1 : pc + 2, on_false = a ? pc + 2 : pc + 1;
        if (op == OP_EQ && (ISK(b) != ISK(c))) {
            int r = ISK(b) ? c : b;
            const TValue *kv = &f->k[INDEXK(ISK(b) ? b : c)];
            int tt = rttype(kv);
            bool identity = ttisnumber(kv) || ttisnil(kv) || ttisboolean(kv) ||
                            ttisshrstring(kv) || ttisLclosure(kv);
            if (identity && !ttisnumber(kv)) {
                e.lw(T1, S1, reg(r) + kTT);
                e.li(T4, (uint32_t)tt);
                e.br(BNE, T1, T4, on_false);
                if (!ttisnil(kv)) {
                    e.lw(T0, S1, reg(r));
                    e.li(T2, ttisboolean(kv) ? (uint32_t)bvalue(kv)
                                             : (uint32_t)(uintptr_t)gcvalue(kv));
                    e.br(BNE, T0, T2, on_false);
                }
                e.jal_to(on_true);
                return;
            }
        }
        bool nb, nc;
        int start = e.n;
        if (!load_rk(b, T0, T1, &nb) || !load_rk(c, T2, T3, &nc)) {
            e.n = start;
            generic(pc);
            e.br(BNE, A0, ZERO, pc + 2);
            e.jal_to(pc + 1);
            return;
        }
        e.addi(T4, ZERO, kNumberTag);
        int checks[2], nchecks = 0;
        if (!nb) { checks[nchecks++] = e.n; e.put(0); }
        if (!nc) { checks[nchecks++] = e.n; e.put(0); }
        if (op == OP_EQ) e.br(BEQ, T0, T2, on_true);
        else if (op == OP_LT) e.br(BLT, T0, T2, on_true);
        else e.br(BGE, T2, T0, on_true);  // b <= c  <=>  !(c < b)
        e.jal_to(on_false);
        int slow = e.n;
        for (int j = 0; j < nchecks; ++j) {
            int tagreg = (j == 0 && !nb) ? T1 : T3;
            e.w[checks[j]] = enc_b((slow - checks[j]) * 4, T4, tagreg, BNE);
        }
        generic(pc);
        e.br(BNE, A0, ZERO, pc + 2);
        e.jal_to(pc + 1);
    }

    bool compile() {
        label = (int *)malloc(sizeof(int) * (f->sizecode + 1));
        if (!label) return false;
        // Prologue: entered with a0 = L, a1 = entry address.
        e.addi(SP, SP, -32);
        e.sw(RA_, SP, 28); e.sw(S0, SP, 24); e.sw(S1, SP, 20);
        e.sw(S2, SP, 16); e.sw(S3, SP, 12); e.sw(S4, SP, 8); e.sw(S5, SP, 4);
        e.mv(S0, A0);
        e.lw(S4, S0, offsetof(lua_State, ci));
        e.lw(S1, S4, offsetof(CallInfo, u.l.base));
        e.lw(T0, S4, offsetof(CallInfo, func));
        e.lw(S3, T0, 0);
        e.lw(T0, S3, offsetof(LClosure, p));
        e.lw(S2, T0, offsetof(Proto, k));
        e.lw(S5, T0, offsetof(Proto, code));
        e.jalr(ZERO, A1, 0);
        for (int pc = 0; pc < f->sizecode && e.ok; ++pc) {
            label[pc] = e.n;
            Instruction i = f->code[pc];
            int a = GETARG_A(i);
            switch (GET_OPCODE(i)) {
            case OP_MOVE:
                e.lw(T0, S1, reg(GETARG_B(i)));
                e.lw(T1, S1, reg(GETARG_B(i)) + kTT);
                e.sw(T0, S1, reg(a));
                e.sw(T1, S1, reg(a) + kTT);
                break;
            case OP_LOADK: {
                int off = GETARG_Bx(i) * 8;
                int src = S2;
                if (off + kTT >= 2048) { e.li(T2, (uint32_t)off); e.add(T2, S2, T2); src = T2; off = 0; }
                e.lw(T0, src, off);
                e.lw(T1, src, off + kTT);
                e.sw(T0, S1, reg(a));
                e.sw(T1, S1, reg(a) + kTT);
                break;
            }
            case OP_LOADBOOL:
                e.addi(T0, ZERO, GETARG_B(i) ? 1 : 0);
                e.addi(T1, ZERO, kBoolTag);
                e.sw(T0, S1, reg(a));
                e.sw(T1, S1, reg(a) + kTT);
                if (GETARG_C(i)) e.jal_to(pc + 2);
                break;
            case OP_LOADNIL:
                for (int r = a; r <= a + GETARG_B(i); ++r) e.sw(ZERO, S1, reg(r) + kTT);
                break;
            case OP_GETUPVAL:
                e.lw(T0, S3, offsetof(LClosure, upvals) + 4 * GETARG_B(i));
                e.lw(T0, T0, offsetof(UpVal, v));
                e.lw(T1, T0, 0);
                e.lw(T2, T0, kTT);
                e.sw(T1, S1, reg(a));
                e.sw(T2, S1, reg(a) + kTT);
                break;
            case OP_ADD: arith(pc, i, true); break;
            case OP_SUB: arith(pc, i, false); break;
            case OP_EQ: case OP_LT: case OP_LE: compare(pc, i); break;
            case OP_TEST: {
                // t2 = l_isfalse(ra)
                e.lw(T0, S1, reg(a));
                e.lw(T1, S1, reg(a) + kTT);
                e.addi(T2, ZERO, 1);
                e.bskip(BEQ, T1, ZERO, 4);           // nil: false
                e.addi(T4, ZERO, kBoolTag);
                e.bskip(BNE, T1, T4, 1);             // not a boolean: true
                e.bskip(BEQ, T0, ZERO, 1);           // false: false
                e.addi(T2, ZERO, 0);
                // C ? isfalse : !isfalse  -> skip the jump
                e.br(GETARG_C(i) ? BNE : BEQ, T2, ZERO, pc + 2);
                e.jal_to(pc + 1);
                break;
            }
            case OP_TESTSET:
                generic(pc);
                e.br(BNE, A0, ZERO, pc + 2);
                e.jal_to(pc + 1);
                break;
            case OP_JMP:
                service(pc);
                if (a > 0) {
                    e.mv(A0, S0);
                    e.addi(A1, ZERO, a);
                    e.call((void *)p8p_native_close);
                    reload_base();
                }
                e.jal_to(pc + 1 + GETARG_sBx(i));
                break;
            case OP_FORLOOP: {
                service(pc);
                e.lw(T0, S1, reg(a));           // idx
                e.lw(T1, S1, reg(a + 1));       // limit
                e.lw(T2, S1, reg(a + 2));       // step
                e.add(T3, T0, T2);              // new idx
                // step > 0 ?  (idx <= new && new <= limit)  :  (new <= idx && limit <= new)
                e.bskip(BLT, ZERO, T2, 3);      // 0 < step -> positive
                e.bskip(BLT, T0, T3, 10);       // negative: idx < new -> exit
                e.bskip(BLT, T3, T1, 9);        // new < limit -> exit
                e.put(enc_j(4 * 3, ZERO));      // -> loop
                e.bskip(BLT, T3, T0, 7);        // positive: new < idx -> exit
                e.bskip(BLT, T1, T3, 6);        // limit < new -> exit
                // loop:
                e.addi(T4, ZERO, kNumberTag);
                e.sw(T3, S1, reg(a));
                e.sw(T4, S1, reg(a) + kTT);
                e.sw(T3, S1, reg(a + 3));
                e.sw(T4, S1, reg(a + 3) + kTT);
                e.jal_to(pc + 1 + GETARG_sBx(i));
                break;
            }
            case OP_FORPREP:
                generic(pc);
                e.jal_to(pc + 1 + GETARG_sBx(i));
                break;
            case OP_TFORCALL:
                helper((void *)p8p_native_tforcall, pc);
                // continues in TFORLOOP after its servicepoint, as the interpreter does
                e.jal_to(kTforloop - (pc + 1));
                break;
            case OP_TFORLOOP: {
                service(pc);
                tforloop_body_at(pc);
                break;
            }
            case OP_CALL:
                service(pc);
            {
                helper((void *)p8p_native_call, pc);
                int pos = skip_begin(BEQ, A0, ZERO);
                exit_at(pc);
                skip_end(pos, BEQ, A0, ZERO);
                break;
            }
            case OP_GETTABUP: case OP_GETTABLE: case OP_SELF: gettable(pc, i); break;
            case OP_SETTABUP: case OP_SETUPVAL:
            case OP_SETTABLE: case OP_NEWTABLE: case OP_MUL: case OP_DIV:
            case OP_MOD: case OP_POW: case OP_IDIV: case OP_BAND: case OP_BOR: case OP_BXOR:
            case OP_SHL: case OP_SHR: case OP_LSHR: case OP_ROTL: case OP_ROTR: case OP_UNM:
            case OP_BNOT: case OP_PEEK: case OP_PEEK2: case OP_PEEK4: case OP_NOT: case OP_LEN:
            case OP_CONCAT: case OP_CLOSURE: case OP_VARARG:
                generic(pc);
                break;
            default:  // RETURN, TAILCALL, LOADKX, SETLIST, EXTRAARG
                exit_at(pc);
                break;
            }
        }
        label[f->sizecode] = e.n;
        exit_at(f->sizecode - 1 < 0 ? 0 : f->sizecode - 1);  // never reached
        // Epilogue: a0 = pc to resume at.
        int epilogue = e.n;
        e.lw(RA_, SP, 28); e.lw(S0, SP, 24); e.lw(S1, SP, 20);
        e.lw(S2, SP, 16); e.lw(S3, SP, 12); e.lw(S4, SP, 8); e.lw(S5, SP, 4);
        e.addi(SP, SP, 32);
        e.jalr(ZERO, RA_, 0);
        int stub_at[8];
        for (int j = 0; j < nstubs; ++j) {
            stub_at[j] = e.n;
            e.mv(A0, S0);
            e.li(T6, (uint32_t)(uintptr_t)stubs[j]);
            e.jalr(ZERO, T6, 0);
        }
        // TFORLOOP bodies entered from TFORCALL skip the servicepoint.
        for (int j = 0; j < e.nfix && e.ok; ++j) {
            int t = e.fix[j].target;
            int dest;
            if (t == kExit) dest = epilogue;
            else if (t <= kStub) dest = stub_at[kStub - t];
            else if (t <= kTforloop) dest = tforloop_entry[kTforloop - t];
            else if (t > f->sizecode) return false;
            else dest = label[t];
            e.w[e.fix[j].pos] = enc_j((dest - e.fix[j].pos) * 4, e.fix[j].rd);
        }
        return e.ok;
    }

    int *tforloop_entry = nullptr;
    void tforloop_body_at(int pc) {
        Instruction i = f->code[pc];
        int a = GETARG_A(i);
        tforloop_entry[pc] = e.n;
        e.lw(T1, S1, reg(a + 1) + kTT);
        e.bskip(BEQ, T1, ZERO, 4);              // nil: loop ends
        e.lw(T0, S1, reg(a + 1));
        e.sw(T0, S1, reg(a));
        e.sw(T1, S1, reg(a) + kTT);
        e.jal_to(pc + 1 + GETARG_sBx(i));
    }
};

}  // namespace

void p8p_native_compile(lua_State *L, Proto *f) {
    (void)L;
    if (f->p8p_native || f->sizecode <= 0) return;
    Compiler c;
    c.f = f;
    c.tforloop_entry = (int *)calloc((size_t)f->sizecode, sizeof(int));
    bool ok = c.tforloop_entry && c.compile();
    if (ok) {
        size_t bytes = sizeof(uint32_t) * (size_t)c.e.n;
        void *code = malloc(bytes);
        lu_int32 *map = (lu_int32 *)malloc(sizeof(lu_int32) * (size_t)f->sizecode);
        if (code && map) {
            memcpy(code, c.e.w, bytes);
            for (int pc = 0; pc < f->sizecode; ++pc) map[pc] = (lu_int32)(c.label[pc] * 4);
            p8p_platform_code_written(code, bytes);
#ifdef P8P_INLINE_DEBUG
            printf("native: function at line %d: %d instructions -> %u bytes at %p\n",
                   f->linedefined, f->sizecode, (unsigned)bytes, code);
#endif
            f->p8p_nmap = map;
            f->p8p_native = code;
        } else {
            free(code);
            free(map);
        }
    }
    free(c.e.w);
    free(c.e.fix);
    free(c.label);
    free(c.tforloop_entry);
}

void p8p_native_free(lua_State *L, Proto *f) {
    (void)L;
    free(f->p8p_native);
    free(f->p8p_nmap);
    f->p8p_native = NULL;
    f->p8p_nmap = NULL;
}

typedef const Instruction *(*NativeEntry)(lua_State *L, void *entry);

const Instruction *p8p_native_run(lua_State *L, const Instruction *pc) {
    CallInfo *ci = L->ci;
    Proto *p = clLvalue(ci->func)->p;
    size_t idx = (size_t)(pc - p->code);
    if (idx >= (size_t)p->sizecode) return pc;       // old code (inliner)
    if (L->hookmask & ~LUA_MASKCOUNT) return pc;     // debug hooks
    return ((NativeEntry)p->p8p_native)(L, (char *)p->p8p_native + p->p8p_nmap[idx]);
}

#endif  // P8P_NATIVE
