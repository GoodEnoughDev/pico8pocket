// Load-time inliner: the first stage of the on-device recompiler.
//
// When a Lua function has been called P8P_HOT_CALLS times (OP_CALL counts,
// patches/z8lua-inliner-hooks.patch), luaV_hotproto rewrites its bytecode
// once: each call of a small global Lua function is replaced by a copy of
// that function's body, behind a guard that the global still holds the
// same closure.  If the guard fails the original call runs, so the rewrite
// never changes behaviour; it only removes call overhead and lets later
// passes see across the call.
//
//   GETTABUP  R env "name"            GETTABUP  R env "name"
//   ...arguments into R+1...          ...arguments into R+1...
//   CALL      R n+1 2          =>     EQ        0 R K(closure)
//                                     JMP       -> fallback
//                                     ...callee body, registers +R+1...
//                                     MOVE      R result
//                                   end:
//                                     ...
//                                   fallback: CALL R n+1 2 ; JMP -> end
//
// The output is ordinary bytecode for the existing interpreter.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef P8P_INLINE_DEBUG
#include <stdio.h>
#define DBG(...) printf(__VA_ARGS__)
#else
#define DBG(...) ((void)0)
#endif
#include "lua.h"
#include "ldo.h"
#include "lfunc.h"
#include "lgc.h"
#include "lmem.h"
#include "lobject.h"
#include "lopcodes.h"
#include "lstate.h"
#include "lstring.h"
#include "ltable.h"
#include "lvm.h"
#if defined(__ELF__)
#define P8P_VM_COLD __attribute__((noinline, section(".p8p_vm_cold")))
#else
#define P8P_VM_COLD __attribute__((noinline))
#endif

#ifndef CREATE_AsBx
#define CREATE_AsBx(o,a,sbx) CREATE_ABx(o, a, cast(unsigned int, (sbx) + MAXARG_sBx))
#endif

namespace {

const int kMaxCalleeCode = 160;  // instructions in an inlined body
const int kMaxDepth = 3;         // callees optimized before being inlined
const int kMaxRounds = 2;        // inline into inlined bodies once more
const int kMaxCode = 4096;       // instructions in a rewritten function

struct Code {
    Instruction *ins = nullptr;
    int *line = nullptr;
    int n = 0, cap = 0;
    bool ok = true;
    void push(Instruction i, int l) {
        if (n == cap) {
            int c = cap ? cap * 2 : 64;
            Instruction *ni = (Instruction *)realloc(ins, sizeof(*ins) * c);
            int *nl = (int *)realloc(line, sizeof(*line) * c);
            if (!ni || !nl) { ok = false; if (ni) ins = ni; if (nl) line = nl; return; }
            ins = ni; line = nl; cap = c;
        }
        ins[n] = i; line[n] = l; ++n;
    }
    void release() { free(ins); free(line); ins = nullptr; line = nullptr; n = cap = 0; }
};

struct Consts {
    TValue *v = nullptr;
    int n = 0, cap = 0;
    bool ok = true;
    int add(const TValue *o) {
        for (int i = 0; i < n; ++i)
            if (ttisequal(&v[i], o) && luaV_rawequalobj(&v[i], o)) return i;
        if (n == cap) {
            int c = cap ? cap * 2 : 64;
            TValue *nv = (TValue *)realloc(v, sizeof(*v) * c);
            if (!nv) { ok = false; return -1; }
            v = nv; cap = c;
        }
        v[n] = *o;
        return n++;
    }
};

struct Fix { int at; int target; };           // jump at 'at' to label/pc 'target'
struct Fixes {
    Fix *f = nullptr; int n = 0, cap = 0; bool ok = true;
    void push(int at, int target) {
        if (n == cap) {
            int c = cap ? cap * 2 : 32;
            Fix *nf = (Fix *)realloc(f, sizeof(*f) * c);
            if (!nf) { ok = false; return; }
            f = nf; cap = c;
        }
        f[n].at = at; f[n].target = target; ++n;
    }
};

bool is_jump(OpCode op) {
    return op == OP_JMP || op == OP_FORLOOP || op == OP_FORPREP || op == OP_TFORLOOP;
}

bool skips_next(Instruction i) {
    OpCode op = GET_OPCODE(i);
    return testTMode(op) || (op == OP_LOADBOOL && GETARG_C(i));
}

// Does instruction 'i' write register 'r'?
bool writes(Instruction i, int r) {
    OpCode op = GET_OPCODE(i);
    int a = GETARG_A(i);
    switch (op) {
    case OP_LOADNIL: return r >= a && r <= a + GETARG_B(i);
    case OP_CALL: case OP_TAILCALL: case OP_VARARG: return r >= a;
    case OP_TFORCALL: return r >= a + 3;
    case OP_FORLOOP: return r == a || r == a + 3;
    case OP_SELF: return r == a || r == a + 1;
    case OP_SETLIST: return false;
    default: return testAMode(op) && a == r;
    }
}

TString *upvalue_name(Proto *p, int idx) {
    return idx < p->sizeupvalues ? p->upvalues[idx].name : nullptr;
}

bool is_env_name(TString *s) {
    return s && s->tsv.len == 4 && memcmp(getstr(s), "_ENV", 4) == 0;
}

// Can 'g' be copied into a caller whose _ENV holds 'env'?
bool inlinable(LClosure *g, const TValue *env, int nargs) {
    Proto *q = g->p;
    // Fewer arguments than parameters is fine: the rest start as nil.
    if (q->is_vararg || q->sizep != 0 || q->numparams < nargs ||
        q->sizecode > kMaxCalleeCode || q->sizecode < 1)
        return false;
    if (g->nupvalues > 1) return false;
    if (g->nupvalues == 1) {
        if (!is_env_name(upvalue_name(q, 0))) return false;
        const TValue *v = g->upvals[0]->v;
        if (!ttistable(v) || !ttistable(env) || hvalue(v) != hvalue(env)) return false;
    }
    for (int j = 0; j < q->sizecode; ++j) {
        Instruction i = q->code[j];
        switch (GET_OPCODE(i)) {
        case OP_VARARG: case OP_CLOSURE: case OP_GETUPVAL:
        case OP_SETUPVAL: case OP_LOADKX: case OP_EXTRAARG:
            return false;
        case OP_TAILCALL:  // 'return f(...)': becomes a call, then the result
            // B == 0 (last argument a call) still works: the copy is a
            // CALL in the same frame, taking arguments up to the top.
            if (j + 1 >= q->sizecode ||
                GET_OPCODE(q->code[j + 1]) != OP_RETURN ||
                GETARG_B(q->code[j + 1]) != 0 || GETARG_A(q->code[j + 1]) != GETARG_A(i))
                return false;
            break;
        case OP_RETURN:
            if (GETARG_B(i) == 0) {
                if (j == 0 || GET_OPCODE(q->code[j - 1]) != OP_TAILCALL) return false;
            } else if (GETARG_B(i) != 1 && GETARG_B(i) != 2) {
                return false;
            }
            if (j > 0 && skips_next(q->code[j - 1])) return false;
            break;
        case OP_JMP:
            if (GETARG_A(i) != 0) return false;
            break;
        case OP_GETTABUP:
            if ((GETARG_B(i) & 0xff) != 0 || g->nupvalues != 1) return false;
            break;
        case OP_SETTABUP:
            if (GETARG_A(i) != 0 || g->nupvalues != 1) return false;
            break;
        case OP_SETLIST:
            if (GETARG_C(i) == 0) return false;
            break;
        default:
            break;
        }
    }
    return true;
}

// True if every return that can run yields exactly one value, so a call
// asking for all results gets one.
bool single_result(Proto *q) {
    int last = q->sizecode - 1;
    for (int j = 0; j <= last; ++j) {
        Instruction i = q->code[j];
        if (GET_OPCODE(i) != OP_RETURN) continue;
        if (GETARG_B(i) == 2) continue;
        if (GETARG_B(i) == 0 && j > 0 && GET_OPCODE(q->code[j - 1]) == OP_TAILCALL) return false;
        // The implicit final return is fine when nothing reaches it.
        if (j == last && j > 0 && GET_OPCODE(q->code[j - 1]) == OP_RETURN &&
            GETARG_B(q->code[j - 1]) == 2) {
            bool targeted = false;
            for (int t = 0; t < q->sizecode; ++t) {
                Instruction ti = q->code[t];
                if (is_jump(GET_OPCODE(ti)) && t + 1 + GETARG_sBx(ti) == j) targeted = true;
            }
            if (!targeted) continue;
        }
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Scalar replacement of short-lived tables.
//
// After inlining, 'p_str(point(x, y))' builds a table only to read its two
// fields back.  A NEWTABLE whose value is only stored into with constant
// string keys, copied with MOVE, and read back with GETTABLE of those keys
// before every copy of it dies is replaced by one register per field:
//
//   NEWTABLE T 0 2          ->  (gone)
//   SETTABLE T "x" a        ->  MOVE  Sx a
//   MOVE     P T            ->  (gone)
//   GETTABLE D P "x"        ->  MOVE  D Sx
//
// Sx are fresh registers above the function's others.  If a guard on the
// way fails and its fallback call still needs the table, the fallback
// rebuilds it from the S registers first.
// ---------------------------------------------------------------------------

struct RegSet {
    uint32_t w[8];
    void clear() { memset(w, 0, sizeof w); }
    void add(int r) { if (r >= 0 && r < 256) w[r >> 5] |= 1u << (r & 31); }
    void add_range(int a, int b) { for (int r = a; r <= b && r < 256; ++r) add(r); }
    bool has(int r) const { return r >= 0 && r < 256 && (w[r >> 5] >> (r & 31)) & 1; }
    bool merge(const RegSet &o) {
        bool changed = false;
        for (int i = 0; i < 8; ++i) { uint32_t v = w[i] | o.w[i]; changed |= v != w[i]; w[i] = v; }
        return changed;
    }
};

// Registers instruction 'i' of function 'f' may read and must write.  Uses
// are over-approximated and definitions under-approximated, which is the
// safe direction for liveness.  'top' bounds "up to the stack top".
void uses_defs(Proto *f, Instruction i, int top, RegSet &use, RegSet &def) {
    use.clear(); def.clear();
    OpCode op = GET_OPCODE(i);
    int a = GETARG_A(i), b = GETARG_B(i), c = GETARG_C(i);
    if (getOpMode(op) == iABC) {
        if (getBMode(op) == OpArgR) use.add(op == OP_GETTABLE ? (b & 0xff) : b);
        if (getBMode(op) == OpArgK && !ISK(b)) use.add(b);
        if (getCMode(op) == OpArgR) use.add(c);
        if (getCMode(op) == OpArgK && !ISK(c)) use.add(c);
    }
    switch (op) {
    case OP_SETTABLE: case OP_SETUPVAL: case OP_TEST: use.add(a); break;
    case OP_CONCAT: use.add_range(b, c); def.add(a); break;
    case OP_SELF: def.add(a); def.add(a + 1); break;
    case OP_LOADNIL: def.add_range(a, a + b); break;
    case OP_CALL: case OP_TAILCALL:
        use.add_range(a, b ? a + b - 1 : top);
        if (op == OP_CALL && c > 1) def.add_range(a, a + c - 2);
        break;
    case OP_RETURN: if (b != 1) use.add_range(a, b ? a + b - 2 : top); break;
    case OP_SETLIST: use.add_range(a, b ? a + b : top); break;
    case OP_VARARG: if (b > 1) def.add_range(a, a + b - 2); break;
    case OP_FORLOOP: use.add_range(a, a + 2); def.add(a); def.add(a + 3); break;
    case OP_FORPREP: use.add(a); use.add(a + 2); def.add(a); break;
    case OP_TFORCALL: use.add_range(a, a + 2); def.add_range(a + 3, a + 2 + c); break;
    case OP_TFORLOOP: use.add(a + 1); def.add(a); break;
    case OP_CLOSURE: {
        def.add(a);
        Proto *np = f->p[GETARG_Bx(i)];
        for (int u = 0; u < np->sizeupvalues; ++u)
            if (np->upvalues[u].instack) use.add(np->upvalues[u].idx);
        break;
    }
    case OP_JMP: case OP_EQ: case OP_LT: case OP_LE: case OP_SETTABUP: case OP_EXTRAARG:
        break;
    default:
        if (testAMode(op)) def.add(a);
        break;
    }
}

int successors(const Code &c, int pc, int out[2]) {
    Instruction i = c.ins[pc];
    OpCode op = GET_OPCODE(i);
    int n = 0;
    switch (op) {
    case OP_JMP: out[n++] = pc + 1 + GETARG_sBx(i); break;
    case OP_FORLOOP: case OP_TFORLOOP:
        out[n++] = pc + 1 + GETARG_sBx(i); out[n++] = pc + 1; break;
    case OP_FORPREP: out[n++] = pc + 1 + GETARG_sBx(i); break;
    case OP_RETURN: case OP_TAILCALL: break;
    case OP_LOADBOOL: out[n++] = GETARG_C(i) ? pc + 2 : pc + 1; break;
    default:
        out[n++] = pc + 1;
        if (testTMode(op)) out[n++] = pc + 2;
        break;
    }
    int m = 0;
    for (int k = 0; k < n; ++k) if (out[k] >= 0 && out[k] < c.n) out[m++] = out[k];
    return m;
}

// live[pc] = registers live on entry to pc.
RegSet *liveness(Proto *f, const Code &c, int top) {
    RegSet *live = (RegSet *)calloc(c.n + 1, sizeof(RegSet));
    RegSet *use = (RegSet *)malloc(sizeof(RegSet) * c.n);
    RegSet *def = (RegSet *)malloc(sizeof(RegSet) * c.n);
    if (!live || !use || !def) { free(live); free(use); free(def); return nullptr; }
    for (int pc = 0; pc < c.n; ++pc) uses_defs(f, c.ins[pc], top, use[pc], def[pc]);
    for (bool changed = true; changed;) {
        changed = false;
        for (int pc = c.n - 1; pc >= 0; --pc) {
            RegSet out; out.clear();
            int s[2], ns = successors(c, pc, s);
            for (int k = 0; k < ns; ++k) out.merge(live[s[k]]);
            RegSet in;
            for (int w = 0; w < 8; ++w) in.w[w] = use[pc].w[w] | (out.w[w] & ~def[pc].w[w]);
            changed |= live[pc].merge(in);
        }
    }
    free(use); free(def);
    return live;
}

// An edit to one instruction: replace it with up to 'n' instructions, and
// optionally insert some before it (a fallback's table rebuild).
struct Edit {
    int nrep = -1;           // -1: keep as is
    Instruction rep[2];
    Instruction *longrep = nullptr;  // used instead of rep when set
    int npre = 0;
    Instruction *pre = nullptr;
    int jumpto = -1;         // longrep ends with a JMP to this old pc
};

// Rebuild 'c' applying edits, re-targeting every jump.
bool relayout(Code &c, Edit *e) {
    int n = c.n;
    int *start = (int *)malloc(sizeof(int) * (n + 1));
    Code out;
    if (!start) return false;
    for (int pc = 0; pc < n; ++pc) {
        start[pc] = out.n;
        for (int k = 0; k < e[pc].npre; ++k) out.push(e[pc].pre[k], c.line[pc]);
        if (e[pc].nrep < 0) out.push(c.ins[pc], c.line[pc]);
        else for (int k = 0; k < e[pc].nrep; ++k)
            out.push(e[pc].longrep ? e[pc].longrep[k] : e[pc].rep[k], c.line[pc]);
    }
    start[n] = out.n;
    // Re-target jumps: an instruction's new position is the first one
    // emitted for it (its own copy is the last).
    int at = 0;
    for (int pc = 0; pc < n; ++pc) {
        at += e[pc].npre;
        int count = e[pc].nrep < 0 ? 1 : e[pc].nrep;
        if (e[pc].nrep < 0 && is_jump(GET_OPCODE(c.ins[pc]))) {
            int t = pc + 1 + GETARG_sBx(c.ins[pc]);
            SETARG_sBx(out.ins[at], start[t] - (at + 1));
        }
        if (e[pc].jumpto >= 0) {
            int last = at + count - 1;
            SETARG_sBx(out.ins[last], start[e[pc].jumpto] - (last + 1));
        }
        at += count;
    }
    free(start);
    if (!out.ok) { out.release(); return false; }
    c.release();
    c = out;
    return true;
}

// Returns the number of tables replaced.
int scalar_replace(Proto *f, Code &c, Consts &k, int &maxstack) {
    int replaced = 0;
    for (int pass = 0; pass < 8; ++pass) {
        RegSet *live = liveness(f, c, maxstack > 0 ? maxstack - 1 : 0);
        if (!live) return replaced;
        bool *target = (bool *)calloc(c.n + 2, 1);
        // Places reached other than by falling through or by a test
        // skipping its jump (the region scan follows that path itself).
        for (int pc = 0; pc < c.n; ++pc) {
            Instruction i = c.ins[pc];
            if (is_jump(GET_OPCODE(i))) {
                int t = pc + 1 + GETARG_sBx(i);
                if (t >= 0 && t < c.n) target[t] = true;
            }
            if (GET_OPCODE(i) == OP_LOADBOOL && GETARG_C(i) && pc + 2 < c.n) target[pc + 2] = true;
        }
        bool done = false;
        for (int p0 = 0; p0 < c.n && !done; ++p0) {
            Instruction t0 = c.ins[p0];
            if (GET_OPCODE(t0) != OP_NEWTABLE || GETARG_B(t0) != 0) continue;
            if (p0 > 0 && testTMode(GET_OPCODE(c.ins[p0 - 1]))) continue;
            const int kMaxFields = 8;
            int nf = 0, fkey[kMaxFields];
            RegSet alias; alias.clear(); alias.add(GETARG_A(t0));
            int guards[16], nguards = 0;
            RegSet guardalias[16];
            int merge[4], nmerge = 0;
            int end = -1;
            bool ok = true;
            for (int pc = p0 + 1; pc < c.n && ok; ++pc) {
                bool anyalias = false;
                for (int w = 0; w < 8; ++w) if (alias.w[w]) anyalias = true;
                if (!anyalias) { end = pc; break; }
                if (target[pc]) {
                    // A fallback rejoining here can take a copy of the rest
                    // of the region instead, if every jump in is such a JMP.
                    bool movable = nmerge < 4;
                    for (int j = 0; j < c.n && movable; ++j) {
                        Instruction ji = c.ins[j];
                        if (!is_jump(GET_OPCODE(ji)) || j + 1 + GETARG_sBx(ji) != pc) continue;
                        if (GET_OPCODE(ji) != OP_JMP || GETARG_A(ji) != 0 || (j >= p0 && j < pc) ||
                            (j > 0 && testTMode(GET_OPCODE(c.ins[j - 1])))) movable = false;
                    }
                    if (!movable || nguards > 0) { end = pc; break; }
                    merge[nmerge++] = pc;
                }
                Instruction i = c.ins[pc];
                OpCode op = GET_OPCODE(i);
                int a = GETARG_A(i), b = GETARG_B(i), cc = GETARG_C(i);
                if (op == OP_EQ && pc + 1 < c.n && GET_OPCODE(c.ins[pc + 1]) == OP_JMP &&
                    !alias.has(b) && (ISK(cc) || !alias.has(cc)) && nguards < 16) {
                    if (nmerge) { end = pc; break; }  // copies may not hold guards
                    guards[nguards] = pc + 2 + GETARG_sBx(c.ins[pc + 1]);
                    guardalias[nguards] = alias;
                    ++nguards; ++pc;   // the JMP is part of the guard
                    continue;
                }
                if (op == OP_SETTABLE && alias.has(a)) {
                    if (!ISK(b) || !ttisshrstring(&k.v[INDEXK(b)]) || alias.has(cc) || nf == kMaxFields) { ok = false; break; }
                    for (int q = 0; q < nf; ++q) if (fkey[q] == INDEXK(b)) ok = false;
                    if (!ok) break;
                    fkey[nf++] = INDEXK(b);
                    continue;
                }
                if (op == OP_MOVE && alias.has(b)) { alias.add(a); continue; }
                if (op == OP_GETTABLE && alias.has(b & 0xff) && (b & ~0xff) == 0) {
                    if (!ISK(cc) || !ttisshrstring(&k.v[INDEXK(cc)])) { ok = false; break; }
                    // reading a key never set is fine: nil
                    RegSet u, d; uses_defs(f, i, maxstack - 1, u, d);
                    if (alias.has(a)) alias.w[a >> 5] &= ~(1u << (a & 31));
                    continue;
                }
                RegSet u, d; uses_defs(f, i, maxstack - 1, u, d);
                for (int w = 0; w < 8; ++w) if (u.w[w] & alias.w[w]) ok = false;
                if (!ok) break;
                if (is_jump(op) || testTMode(op) || op == OP_RETURN || op == OP_TAILCALL ||
                    op == OP_LOADBOOL) { end = pc; break; }
                for (int w = 0; w < 8; ++w) alias.w[w] &= ~d.w[w];
            }
            if (!ok || end < 0 || nf == 0) continue;
            // Every copy still holding the table must be dead where the
            // region ends.
            for (int w = 0; w < 8; ++w) if (alias.w[w] & live[end].w[w]) ok = false;
            if (!ok) continue;
            if (maxstack + nf >= MAXSTACK - 2) continue;
            int sreg = maxstack;
            Edit *e = (Edit *)calloc(c.n, sizeof(Edit));
            Instruction *pre = (Instruction *)malloc(sizeof(Instruction) * (nguards + 1) * (kMaxFields + 4));
            if (!e || !pre) { free(e); free(pre); continue; }
            for (int q = 0; q < c.n; ++q) { e[q].nrep = -1; e[q].jumpto = -1; }  // calloc'd
            e[p0].nrep = 0;
            RegSet al; al.clear(); al.add(GETARG_A(t0));
            int npre_total = 0;
            for (int pc = p0 + 1; pc < end; ++pc) {
                Instruction i = c.ins[pc];
                OpCode op = GET_OPCODE(i);
                int a = GETARG_A(i), b = GETARG_B(i), cc = GETARG_C(i);
                if (op == OP_EQ && pc + 1 < end && GET_OPCODE(c.ins[pc + 1]) == OP_JMP &&
                    !al.has(b)) { ++pc; continue; }
                if (op == OP_SETTABLE && al.has(a)) {
                    int q = 0; while (fkey[q] != INDEXK(b)) ++q;
                    e[pc].nrep = 1;
                    e[pc].rep[0] = ISK(cc) ? CREATE_ABx(OP_LOADK, sreg + q, INDEXK(cc))
                                           : CREATE_ABC(OP_MOVE, sreg + q, cc, 0);
                    continue;
                }
                if (op == OP_MOVE && al.has(b)) { al.add(a); e[pc].nrep = 0; continue; }
                if (op == OP_GETTABLE && al.has(b & 0xff) && (b & ~0xff) == 0) {
                    int q = 0; while (q < nf && fkey[q] != INDEXK(cc)) ++q;
                    e[pc].nrep = 1;
                    e[pc].rep[0] = q < nf ? CREATE_ABC(OP_MOVE, a, sreg + q, 0)
                                          : CREATE_ABC(OP_LOADNIL, a, 0, 0);
                    if (al.has(a)) al.w[a >> 5] &= ~(1u << (a & 31));
                    continue;
                }
                RegSet u, d; uses_defs(f, i, maxstack - 1, u, d);
                for (int w = 0; w < 8; ++w) al.w[w] &= ~d.w[w];
            }
            // Fallbacks that still need the table get it rebuilt.  A field
            // not yet stored when the guard runs would read as missing; a
            // guard before the last store would see the table half built,
            // so rebuild only from fields stored before that guard.
            for (int g = 0; g < nguards && ok; ++g) {
                int tpc = guards[g];
                RegSet need; need.clear();
                for (int w = 0; w < 8; ++w) need.w[w] = guardalias[g].w[w] & live[tpc].w[w];
                int first = -1;
                for (int r = 0; r < 256; ++r) if (need.has(r)) { first = r; break; }
                if (first < 0) continue;
                // which fields were stored before this guard?
                int gpc = -1;
                for (int pc = p0 + 1; pc < end; ++pc)
                    if (GET_OPCODE(c.ins[pc]) == OP_JMP && pc + 1 + GETARG_sBx(c.ins[pc]) == tpc) gpc = pc;
                Instruction *pp = pre + npre_total;
                int np = 0;
                pp[np++] = CREATE_ABC(OP_NEWTABLE, first, 0, luaO_int2fb(nf));
                for (int q = 0; q < nf; ++q) {
                    bool stored = false;
                    for (int pc = p0 + 1; pc < gpc; ++pc) {
                        Instruction i = c.ins[pc];
                        if (GET_OPCODE(i) == OP_SETTABLE && ISK(GETARG_B(i)) &&
                            INDEXK(GETARG_B(i)) == fkey[q] && e[pc].nrep == 1) stored = true;
                    }
                    if (stored)
                        pp[np++] = CREATE_ABC(OP_SETTABLE, first, RKASK(fkey[q]), sreg + q);
                }
                for (int r = first + 1; r < 256; ++r)
                    if (need.has(r)) pp[np++] = CREATE_ABC(OP_MOVE, r, first, 0);
                if (fkey[nf - 1] > MAXINDEXRK || e[tpc].npre) { ok = false; break; }
                e[tpc].pre = pp; e[tpc].npre = np;
                npre_total += np;
            }
            // Jumps rejoining the region get the original instructions from
            // their target to the region's end, then go to the end.
            Instruction *copies = nullptr;
            int ncopies = 0;
            for (int m = 0; m < nmerge && ok; ++m) {
                int len = end - merge[m];
                for (int j = 0; j < c.n && ok; ++j) {
                    Instruction ji = c.ins[j];
                    if (!is_jump(GET_OPCODE(ji)) || j + 1 + GETARG_sBx(ji) != merge[m]) continue;
                    Instruction *nc = (Instruction *)realloc(copies, sizeof(Instruction) * (ncopies + len + 1));
                    if (!nc) { ok = false; break; }
                    copies = nc;
                    e[j].longrep = copies + ncopies;  // fixed up below after all reallocs
                    e[j].nrep = len + 1;
                    e[j].jumpto = end;
                    for (int q = 0; q < len; ++q) copies[ncopies + q] = c.ins[merge[m] + q];
                    copies[ncopies + len] = CREATE_AsBx(OP_JMP, 0, 0);
                    e[j].rep[0] = (Instruction)ncopies;  // offset, resolved below
                    ncopies += len + 1;
                }
            }
            for (int j = 0; j < c.n && ok; ++j)
                if (e[j].jumpto >= 0) e[j].longrep = copies + e[j].rep[0];
            DBG("  sr apply p0=%d end=%d merges=%d copies=%d guards=%d\n", p0, end, nmerge, ncopies, nguards);
            if (ok && relayout(c, e)) {
                DBG("  sr relayout done n=%d\n", c.n);
                maxstack += nf;
                ++replaced;
                done = true;   // positions changed: recompute and look again
            }
            free(e); free(pre); free(copies);
        }
        free(live); free(target);
        if (!done) break;
    }
    return replaced;
}

void optimize(lua_State *L, LClosure *cl, int depth);

struct Rewriter {
    lua_State *L;
    LClosure *cl;
    int envidx;
    const TValue *env;
    Consts k;
    int maxstack;
    int sites = 0;
    int depth = 0;

    // Remap an RK operand of the callee.  Returns -1 when a constant would
    // land beyond what an RK field can address.
    int rk(int x, Proto *q, int base) {
        if (ISK(x)) {
            int c = k.add(&q->k[INDEXK(x)]);
            if (c < 0 || c > MAXINDEXRK) return -1;
            return RKASK(c);
        }
        return x + base;
    }

    // Copy callee 'g' at a call site: R = function register, want = results
    // wanted (0 or 1).  Appends to 'out'; returns false (and leaves 'out'
    // and 'k' as they were) if something cannot be encoded.
    bool emit_body(Code &out, LClosure *g, int R, int nargs, int want, int line,
                   Fixes &tolocal, int *endlabels, int &nend) {
        Proto *q = g->p;
        int base = R + 1;
        int startn = out.n, startk = k.n;
        if (nargs < q->numparams)  // missing arguments are nil
            out.push(CREATE_ABC(OP_LOADNIL, base + nargs, q->numparams - nargs - 1, 0), line);
        int *map = (int *)malloc(sizeof(int) * (q->sizecode + 1));
        Fixes inner;
        bool ok = map != nullptr;
        nend = 0;
        // The implicit 'return' after a final 'return x' is unreachable
        // unless something jumps to it; then it is not skipped.
        int last = q->sizecode - 1;
        bool skipfinal = last > 0 && GET_OPCODE(q->code[last]) == OP_RETURN &&
                         GET_OPCODE(q->code[last - 1]) == OP_RETURN &&
                         GETARG_B(q->code[last - 1]) != 1;
        for (int t = 0; skipfinal && t < q->sizecode; ++t) {
            Instruction ti = q->code[t];
            if (is_jump(GET_OPCODE(ti)) && t + 1 + GETARG_sBx(ti) == last) skipfinal = false;
        }
        int lastemitted = skipfinal ? last - 1 : last;
        for (int j = 0; ok && j < q->sizecode; ++j) {
            map[j] = out.n;
            Instruction i = q->code[j];
            OpCode op = GET_OPCODE(i);
            int a = GETARG_A(i);
            if (op == OP_TAILCALL) {
                // Call it, keep one result (or none) and leave like a return.
                out.push(CREATE_ABC(OP_CALL, a + base, GETARG_B(i), want + 1), line);
                if (want == 1) out.push(CREATE_ABC(OP_MOVE, R, a + base, 0), line);
                continue;
            }
            if (op == OP_RETURN && GETARG_B(i) == 0) {  // follows the tail call
                if (j != lastemitted) {
                    out.push(CREATE_AsBx(OP_JMP, 0, 0), line);
                    endlabels[nend++] = out.n - 1;
                }
                continue;
            }
            if (op == OP_RETURN) {
                if (j == last && skipfinal) continue;
                if (want == 1) {
                    if (GETARG_B(i) == 2) out.push(CREATE_ABC(OP_MOVE, R, a + base, 0), line);
                    else out.push(CREATE_ABC(OP_LOADNIL, R, 0, 0), line);
                }
                if (j != lastemitted) {  // the last one falls through to the end
                    out.push(CREATE_AsBx(OP_JMP, 0, 0), line);
                    endlabels[nend++] = out.n - 1;
                }
                continue;
            }
            int b = GETARG_B(i), c = GETARG_C(i);
            enum OpMode mode = getOpMode(op);
            Instruction o;
            if (mode == iABx) {
                if (op != OP_LOADK) { ok = false; break; }
                int kk = k.add(&q->k[GETARG_Bx(i)]);
                if (kk < 0 || kk > MAXARG_Bx) { ok = false; break; }
                o = CREATE_ABx(op, a + base, kk);
            } else if (mode == iAsBx) {
                int na = (op == OP_JMP) ? 0 : a + base;
                o = CREATE_AsBx(op, na, 0);
                inner.push(out.n, j + 1 + GETARG_sBx(i));
            } else {
                int na = a + base;
                if (op == OP_SETTABUP) na = envidx;
                else if (op == OP_EQ || op == OP_LT || op == OP_LE) na = a;
                int nb = b, nc = c;
                switch (getBMode(op)) {
                case OpArgK: nb = rk(b, q, base); break;
                case OpArgR:
                    if (op == OP_GETTABLE) nb = ((b & 0xff) + base) | (b & ~0xff);
                    else nb = b + base;
                    break;
                default: break;
                }
                if (op == OP_GETTABUP) nb = envidx | (b & ~0xff);
                switch (getCMode(op)) {
                case OpArgK: nc = rk(c, q, base); break;
                case OpArgR: nc = c + base; break;
                default: break;
                }
                if (nb < 0 || nc < 0 || na > MAXARG_A || (nb & 0xff) > MAXARG_A ||
                    (getCMode(op) == OpArgR && nc > MAXARG_A)) { ok = false; break; }
                o = CREATE_ABC(op, na, nb, nc);
            }
            out.push(o, line);
        }
        if (ok) {
            map[q->sizecode] = out.n;
            for (int t = 0; t < inner.n; ++t) {
                int at = inner.f[t].at;
                SETARG_sBx(out.ins[at], map[inner.f[t].target] - (at + 1));
            }
        }
        free(map);
        free(inner.f);
        ok = ok && out.ok && k.ok && inner.ok;
        if (!ok) { out.n = startn; k.n = startk; nend = 0; }
        (void)tolocal;
        return ok;
    }

    // One pass over 'in'.  Returns true if anything was inlined.
    bool round(const Code &in, Code &out) {
        int n = in.n;
        bool *target = (bool *)calloc(n + 2, 1);
        int *newpc = (int *)malloc(sizeof(int) * (n + 1));
        Fixes jumps, fallbacks;            // fallbacks: at = guard JMP, target = site index
        // A multret site's fallback also runs the original consumer (which
        // takes however many results the call left), then resumes after it.
        struct Site { Instruction call; int line; int end; bool multret;
                      Instruction consumer; int resume; };
        Site *site = (Site *)malloc(sizeof(Site) * (n + 1));
        int nsite = 0;
        bool changed = false;
        int override_pc = -1;
        Instruction override_ins = 0;
        if (!target || !newpc || !site) { free(target); free(newpc); free(site); return false; }
        for (int pc = 0; pc < n; ++pc) {
            Instruction i = in.ins[pc];
            if (is_jump(GET_OPCODE(i))) {
                int t = pc + 1 + GETARG_sBx(i);
                if (t >= 0 && t <= n) target[t] = true;
            }
            if (skips_next(i) && pc + 2 <= n) target[pc + 2] = true;
        }
        for (int pc = 0; pc < n; ++pc) {
            newpc[pc] = out.n;
            Instruction i = in.ins[pc];
            OpCode op = GET_OPCODE(i);
            LClosure *g = nullptr;
            int R = GETARG_A(i);
            if (pc == override_pc) i = override_ins;
            op = GET_OPCODE(i);
            int want = GETARG_C(i) - 1;
            // A call whose results run up to the stack top ('f(g(x))') counts
            // as wanting one when the next instruction takes them.
            bool multret = op == OP_CALL && GETARG_C(i) == 0 && pc + 1 < n &&
                           GET_OPCODE(in.ins[pc + 1]) == OP_CALL &&
                           GETARG_B(in.ins[pc + 1]) == 0 &&
                           GETARG_A(in.ins[pc + 1]) < R && !target[pc + 1];
            if (multret) want = 1;
            if (op == OP_CALL && GETARG_B(i) >= 1 && (want == 0 || want == 1) &&
                !target[pc]) {
                // Find the instruction that loaded the function register.
                int def = -1;
                for (int j = pc - 1; j >= 0; --j) {
                    if (writes(in.ins[j], R)) { def = j; break; }
                    if (target[j] || is_jump(GET_OPCODE(in.ins[j]))) break;
                }
                if (def >= 0 && GET_OPCODE(in.ins[def]) == OP_GETTABUP &&
                    (GETARG_B(in.ins[def]) & 0xff) == envidx && ISK(GETARG_C(in.ins[def]))) {
                    bool clean = true;
                    for (int j = def + 1; j <= pc; ++j) if (target[j]) clean = false;
                    const TValue *key = &k.v[INDEXK(GETARG_C(in.ins[def]))];
                    if (clean && ttisshrstring(key) && ttistable(env)) {
                        const TValue *fv = luaH_getstr(hvalue(env), rawtsvalue(key));
                        // Inline callees' own callees first, so a body is
                        // copied already flattened.
                        if (ttisLclosure(fv) && clLvalue(fv)->p != cl->p &&
                            !clLvalue(fv)->p->p8p_done && depth < kMaxDepth)
                            optimize(L, clLvalue(fv), depth + 1);
                        if (ttisLclosure(fv) && clLvalue(fv)->p != cl->p &&
                            R + 1 + clLvalue(fv)->p->maxstacksize < MAXSTACK - 2 &&
                            inlinable(clLvalue(fv), env, GETARG_B(i) - 1) &&
                            (!multret || single_result(clLvalue(fv)->p)))
                            g = clLvalue(fv);
                    }
                }
            }
            if (g) {
                TValue gv;
                setclLvalue(L, &gv, g);
                int startn = out.n, startk = k.n;
                int kc = k.add(&gv);
                if (kc >= 0 && kc <= MAXINDEXRK) {
                    out.push(CREATE_ABC(OP_EQ, 0, R, RKASK(kc)), in.line[pc]);
                    out.push(CREATE_AsBx(OP_JMP, 0, 0), in.line[pc]);
                    int guardjmp = out.n - 1;
                    int ends[kMaxCalleeCode + 2], nend = 0;
                    Fixes unused;
                    if (out.ok && emit_body(out, g, R, GETARG_B(i) - 1, want, in.line[pc], unused, ends, nend)) {
                        int end = out.n;
                        for (int e = 0; e < nend; ++e)
                            SETARG_sBx(out.ins[ends[e]], end - (ends[e] + 1));
                        site[nsite].call = i; site[nsite].line = in.line[pc]; site[nsite].end = end;
                        site[nsite].multret = multret;
                        site[nsite].consumer = multret ? in.ins[pc + 1] : 0;
                        site[nsite].resume = pc + 2;
                        fallbacks.push(guardjmp, nsite);
                        ++nsite;
                        int need = R + 1 + g->p->maxstacksize;
                        if (need > maxstack) maxstack = need;
                        changed = true;
                        ++sites;
                        if (multret) {  // the consumer now takes exactly R
                            override_pc = pc + 1;
                            override_ins = in.ins[pc + 1];
                            SETARG_B(override_ins, R - GETARG_A(override_ins) + 1);
                        }
                        continue;
                    }
                }
                out.n = startn; k.n = startk;
            }
            out.push(i, in.line[pc]);
            if (is_jump(op)) jumps.push(out.n - 1, pc + 1 + GETARG_sBx(i));
        }
        newpc[n] = out.n;
        for (int f = 0; f < fallbacks.n; ++f) {
            int at = fallbacks.f[f].at;
            Site &s = site[fallbacks.f[f].target];
            SETARG_sBx(out.ins[at], out.n - (at + 1));
            out.push(s.call, s.line);
            if (s.multret) out.push(s.consumer, s.line);
            out.push(CREATE_AsBx(OP_JMP, 0, 0), s.line);
            SETARG_sBx(out.ins[out.n - 1], (s.multret ? newpc[s.resume] : s.end) - out.n);
        }
        for (int j = 0; j < jumps.n; ++j) {
            int at = jumps.f[j].at, t = jumps.f[j].target;
            SETARG_sBx(out.ins[at], newpc[t] - (at + 1));
        }
        bool ok = out.ok && k.ok && jumps.ok && fallbacks.ok && out.n <= kMaxCode;
        free(target); free(newpc); free(site); free(jumps.f); free(fallbacks.f);
        return ok && changed;
    }
};

}  // namespace

namespace {
void optimize(lua_State *L, LClosure *cl, int depth) {
    Proto *f = cl->p;
    // Functions flattened into a caller keep counting, so they can still get
    // native code (vm_native.cpp) once they are hot themselves.
    if (depth == 0) f->p8p_countdown = 0xffff;
    if (f->p8p_done) return;
    f->p8p_done = 1;
    if (f->sizelineinfo != f->sizecode) return;  // stripped debug info
    int envidx = -1;
    for (int u = 0; u < cl->nupvalues && u < f->sizeupvalues; ++u)
        if (is_env_name(f->upvalues[u].name)) { envidx = u; break; }
    if (envidx < 0) return;
    Rewriter rw;
    rw.L = L; rw.cl = cl; rw.envidx = envidx; rw.env = cl->upvals[envidx]->v;
    rw.maxstack = f->maxstacksize;
    rw.depth = depth;
    for (int i = 0; i < f->sizek; ++i) if (rw.k.add(&f->k[i]) != i) { free(rw.k.v); return; }
    Code cur;
    for (int i = 0; i < f->sizecode; ++i) cur.push(f->code[i], f->lineinfo[i]);
    bool any = false;
    for (int r = 0; r < kMaxRounds && cur.ok; ++r) {
        Code next;
        if (!rw.round(cur, next)) { next.release(); break; }
        cur.release();
        cur = next;
        any = true;
    }
    DBG("inline: function at line %d: %d sites, %d -> %d instructions\n",
        f->linedefined, rw.sites, f->sizecode, cur.n);
    int tables = scalar_replace(f, cur, rw.k, rw.maxstack);
    DBG("  replaced %d tables\n", tables);
#if defined(P8P_INLINE_DEBUG) && defined(P8P_INLINE_DUMP)
    // INLINE_DUMP=<line> in profile.sh: list the rewritten code of the
    // function defined at that line.
    if (f->linedefined == P8P_INLINE_DUMP) {
        for (int pc = 0; pc < cur.n; ++pc) {
            Instruction in = cur.ins[pc];
            OpCode op = GET_OPCODE(in);
            printf("  %4d [%4d] %-9s %3d", pc, cur.line[pc], luaP_opnames[op], GETARG_A(in));
            if (getOpMode(op) == iABC) {
                int b = GETARG_B(in), c = GETARG_C(in);
                printf(" %4d %4d", b, c);
                for (int x = 0; x < 2; ++x) {
                    int v = x ? c : b;
                    if ((x ? getCMode(op) : getBMode(op)) == OpArgK && ISK(v & 0xff) &&
                        INDEXK(v & 0xff) < rw.k.n && ttisstring(&rw.k.v[INDEXK(v & 0xff)]))
                        printf(" \"%s\"", svalue(&rw.k.v[INDEXK(v & 0xff)]));
                }
            } else if (getOpMode(op) == iABx) {
                printf(" %4d", GETARG_Bx(in));
                if (op == OP_LOADK && ttisstring(&rw.k.v[GETARG_Bx(in)]))
                    printf(" \"%s\"", svalue(&rw.k.v[GETARG_Bx(in)]));
            } else {
                printf(" %4d -> %d", GETARG_sBx(in), pc + 1 + GETARG_sBx(in));
            }
            printf("\n");
        }
    }
#endif
    if (tables) any = true;
    if (!any || !cur.ok || rw.maxstack >= MAXSTACK) { cur.release(); free(rw.k.v); return; }
    // Commit: new constant, code, line and hint arrays; keep the old code.
    int nk = rw.k.n;
    TValue *k = luaM_newvector(L, nk, TValue);
    for (int i = 0; i < nk; ++i) setobj(L, &k[i], &rw.k.v[i]);
    Instruction *code = luaM_newvector(L, cur.n, Instruction);
    int *line = luaM_newvector(L, cur.n, int);
    lu_int32 *icache = luaM_newvector(L, cur.n, lu_int32);
    memcpy(code, cur.ins, sizeof(Instruction) * cur.n);
    memcpy(line, cur.line, sizeof(int) * cur.n);
    for (int i = 0; i < cur.n; ++i) icache[i] = 0xffffffffu;
    luaM_freearray(L, f->k, f->sizek);
    f->k = k; f->sizek = nk;
    for (int i = 0; i < nk; ++i)
        if (iscollectable(&k[i])) luaC_objbarrier(L, f, gcvalue(&k[i]));
    f->p8p_oldcode = f->code; f->p8p_oldsizecode = f->sizecode;
    f->p8p_oldlineinfo = f->lineinfo; f->p8p_oldsizelineinfo = f->sizelineinfo;
    f->p8p_oldicache = f->icache;
    f->code = code; f->sizecode = cur.n;
    f->lineinfo = line; f->sizelineinfo = cur.n;
    f->icache = icache;
    f->maxstacksize = cast_byte(rw.maxstack);
    cur.release();
    free(rw.k.v);
}
}  // namespace

P8P_VM_COLD
#ifdef P8P_NATIVE
void p8p_native_compile(lua_State *L, Proto *f);  // vm_native.cpp
#endif

void luaV_hotproto(lua_State *L, LClosure *cl) {
    optimize(L, cl, 0);
#ifdef P8P_NATIVE
    p8p_native_compile(L, cl->p);
#endif
}
