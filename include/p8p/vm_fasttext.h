#ifndef P8P_VM_FASTTEXT_H
#define P8P_VM_FASTTEXT_H

#include "of_fastram.h"

/*
 * z8lua is compiled as C++ in the Pocket build.  A section attribute on a
 * prior declaration is inherited by the definition in lvm.cpp, so we can put
 * the upstream VM dispatch loop in openfpgaOS BRAM without patching the pinned
 * dependency itself.
 */
struct lua_State;
struct lua_TValue;
struct Table;
union TString;

/* The inline table fast path is shared by several opcodes; keep one BRAM
 * copy rather than inlining it into each handler of the BRAM-resident
 * dispatch loop. */
#define LUAI_VM_HOT OF_FASTTEXT

/* luaM_realloc_ calls the runtime's pool allocator directly
 * (patches/z8lua-direct-alloc.patch). */
#include <stddef.h>
void *p8p_lua_alloc(void *ud, void *pointer, size_t old_size, size_t new_size);
#define LUAI_ALLOC p8p_lua_alloc

/* OP_CALL hands hot functions to the load-time inliner
 * (src/runtime/vm_inline.cpp, patches/z8lua-inliner-hooks.patch). */
#define P8P_INLINER 1

/* Experimental: hot functions then get native code
 * (src/runtime/vm_native.cpp, patches/z8lua-native.patch).  RV32 only;
 * enabled by `make package NATIVE=1` or NATIVE=1 profile.sh. */
#if defined(__riscv) && __riscv_xlen == 32 && defined(P8P_ENABLE_NATIVE)
#define P8P_NATIVE 1
#endif

OF_FASTTEXT void luaV_execute(struct lua_State *lua);
OF_FASTTEXT int luaD_precall(struct lua_State *lua, struct lua_TValue *function,
                             int result_count);
OF_FASTTEXT void luaD_call(struct lua_State *lua, struct lua_TValue *function,
                           int result_count, int allow_yield);
OF_FASTTEXT int luaD_poscall(struct lua_State *lua,
                             struct lua_TValue *first_result);
OF_FASTTEXT void luaD_callcfast(struct lua_State *lua,
                                struct lua_TValue *function, int result_count);
/* luaV_gettable/luaV_settable are now only the slow path behind the inline
 * table fast path (patches/z8lua-vm-fastpath.patch); their BRAM goes to the
 * larger luaV_execute instead. */
/* luaV_equalobj_ now only handles tables, userdata and long strings: OP_EQ
 * compares numbers, nil, booleans and short strings inline
 * (patches/z8lua-eq-fastpath.patch), so its BRAM went to the __index chain
 * call sites. */
/* luaV_lessthan is only the slow path now that OP_LT/OP_LE compare numbers
 * inline (patches/z8lua-vm-tuning.patch); fastchain and the icache miss
 * path also live in SDRAM, leaving BRAM to the dispatch loop. */
OF_FASTTEXT const struct lua_TValue *luaV_tonumber(
    const struct lua_TValue *object, struct lua_TValue *number);
OF_FASTTEXT const struct lua_TValue *luaH_get(
    struct Table *table, const struct lua_TValue *key);
OF_FASTTEXT const struct lua_TValue *luaH_getint(struct Table *table, int key);
OF_FASTTEXT const struct lua_TValue *luaH_getstr(
    struct Table *table, union TString *key);
/* luaH_getn (#t, add, rawlen) runs a few hundred times a frame, too few to
 * earn BRAM, which the dispatch loop needs; noinline keeps LTO from copying
 * it into luaV_execute instead. */
__attribute__((noinline)) int luaH_getn(struct Table *table);

#endif
