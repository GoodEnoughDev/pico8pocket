--[[ all() and __index fast-path edge cases; run like inliner_test.lua and
look for 'setup returned 1'. ]]
(function()
 local A={} local B={n=1} local C={n=2} local D={n=3}
 local t={B,C,D} local seen=""
 for e in all(t) do seen=seen..e.n if e==B then del(t,B) end end
 if seen~="123" then return 201 end
 local u={B,C} local c=0
 for x,y in all(u) do if y~=nil then return 202 end c+=1 end
 if c~=2 then return 203 end
 local m={B,C} c=0
 for e in all(m) do c+=1 if c==1 then m[2]=nil end end
 if c~=1 then return 204 end
 local g={B,C} c=0
 for e in all(g) do c+=1 if c==1 then add(g,D) end end
 if c~=3 then return 205 end
 local s={1,B,"x",C} c=0
 for e in all(s) do c+=1 end
 if c~=4 then return 206 end
 local base={hp=5} base.__index=base function base:hit() return self.hp*2 end
 local mid=setmetatable({sp=7},base) mid.__index=mid
 local o=setmetatable({},mid)
 if o.hp~=5 or o.sp~=7 or o.zz~=nil or o:hit()~=10 then return 207 end
 o.hp=9 if o:hit()~=18 then return 208 end
 local f=setmetatable({},{__index=function(t,k) return k.."!" end})
 if f.ab~="ab!" then return 209 end
 local mixed=setmetatable({},setmetatable({__index={}},{}))
 local plain={a=1} if plain.b~=nil or plain.a~=1 then return 210 end
 local chain=setmetatable({},{__index=setmetatable({},{__index=function(t,k) return 42 end})})
 if chain.q~=42 then return 211 end
 return 1
end)()
