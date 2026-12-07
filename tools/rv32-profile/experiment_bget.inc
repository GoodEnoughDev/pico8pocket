// Recompiler-ceiling experiment (EXPERIMENT=bget): Bunny Survivor's spatial
// hash lookup, hand-translated the way an optimizing compiler would after
// inlining coords(), point() and p_str() and dropping the throwaway point
// tables.  Uses only the public Lua API, so table and string work costs the
// same as in the VM; what goes away is dispatch, operand decoding, three
// Lua calls per neighbour and the short-lived tables.
//   function bget(_b, p)
//     local p = coords(p, _b.size)
//     local _ = {}
//     for o in all(_9) do
//       local found = _b[p_str(point(p.x+o.x,p.y+o.y))]
//       if found then for e in all(found) do add(_,e) end end
//     end
//     return _
//   end
static z8::fix32 field_number(lua_State *L, int index, const char *name) {
    lua_getfield(L, index, name);
    z8::fix32 value = lua_tonumber(L, -1);
    lua_pop(L, 1);
    return value;
}

static int experiment_bget(lua_State *L) {
    z8::fix32 inv = z8::fix32(1) / field_number(L, 1, "size");
    z8::fix32 cx = z8::fix32::floor(field_number(L, 2, "x") * inv);
    z8::fix32 cy = z8::fix32::floor(field_number(L, 2, "y") * inv);
    lua_settop(L, 2);
    lua_createtable(L, 0, 0);              // 3: result
    lua_getglobal(L, "_9");                // 4: neighbour offsets
    int count = 0;
    int offsets = (int)lua_rawlen(L, 4);
    for (int i = 1; i <= offsets; ++i) {
        lua_rawgeti(L, 4, i);              // 5: o
        z8::fix32 kx = cx + field_number(L, 5, "x");
        z8::fix32 ky = cy + field_number(L, 5, "y");
        lua_pop(L, 1);
        lua_pushnumber(L, kx);
        lua_pushliteral(L, ",");
        lua_pushnumber(L, ky);
        lua_concat(L, 3);                  // 5: key
        lua_gettable(L, 1);                // 5: _b[key]
        if (lua_toboolean(L, 5)) {
            int n = (int)lua_rawlen(L, 5);
            for (int j = 1; j <= n; ++j) {
                lua_rawgeti(L, 5, j);
                if (lua_isnil(L, -1)) { lua_pop(L, 1); continue; }
                lua_rawseti(L, 3, ++count);
            }
        }
        lua_pop(L, 1);
    }
    lua_settop(L, 3);
    return 1;
}

static void install_experiment(p8p_runtime_t *rt) {
    lua_register(rt->lua, "bget", experiment_bget);
}
