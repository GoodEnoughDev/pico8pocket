// Like experiment_bget, but without inlining: bget itself is compiled, and
// it still calls coords(), point() and p_str() as Lua functions, as a simple
// one-function-at-a-time recompiler would.
static int experiment_bget_calls(lua_State *L) {
    lua_settop(L, 2);
    lua_getglobal(L, "coords");            // 3
    lua_pushvalue(L, 2);
    lua_getfield(L, 1, "size");
    lua_call(L, 2, 1);                     // 3: p (cell)
    lua_createtable(L, 0, 0);              // 4: result
    lua_getglobal(L, "_9");                // 5
    int count = 0;
    int offsets = (int)lua_rawlen(L, 5);
    for (int i = 1; i <= offsets; ++i) {
        lua_getglobal(L, "p_str");         // 6
        lua_getglobal(L, "point");         // 7
        lua_rawgeti(L, 5, i);              // 8: o
        lua_getfield(L, 3, "x");
        lua_getfield(L, 8, "x");
        lua_arith(L, LUA_OPADD);           // 9
        lua_getfield(L, 3, "y");
        lua_getfield(L, 8, "y");
        lua_arith(L, LUA_OPADD);           // 10
        lua_remove(L, 8);                  // 8, 9: x, y
        lua_call(L, 2, 1);                 // 7: point
        lua_call(L, 1, 1);                 // 6: key
        lua_gettable(L, 1);                // 6: found
        if (lua_toboolean(L, 6)) {
            int n = (int)lua_rawlen(L, 6);
            for (int j = 1; j <= n; ++j) {
                lua_rawgeti(L, 6, j);
                if (lua_isnil(L, -1)) { lua_pop(L, 1); continue; }
                lua_rawseti(L, 4, ++count);
            }
        }
        lua_pop(L, 1);
    }
    lua_settop(L, 4);
    return 1;
}

static void install_experiment(p8p_runtime_t *rt) {
    lua_register(rt->lua, "bget", experiment_bget_calls);
}
