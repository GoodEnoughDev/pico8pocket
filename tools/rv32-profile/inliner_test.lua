--[[ Inliner edge cases for the profiler harness: the expression returns 1,
or the number of the failed check.  Run with:
  QUICK=1 tools/rv32-profile/profile.sh CART "$(tr '\n' ' ' < tools/rv32-profile/inliner_test.lua)" 1 1
and look for 'setup returned 1'. ]]
(function()
 function ipt(x,y) return {x=x,y=y} end
 function istr(p) return p.x..","..p.y end
 function icoords(p,s) return ipt(flr(p.x/s),flr(p.y/s)) end
 function ikey(q,s) local c=icoords(q,s) return istr(ipt(c.x+1,c.y-1)) end
 function iuse(n) local t={} for i=1,n do local k=ikey({x=i*8,y=i*3},8) t[#t+1]=k end return t end
 local a=iuse(300) if not (a[1]=="2,-1" and a[300]=="301,111") then return 101 end
 ipt=function(x,y) return {x=x*2,y=y} end
 local b=iuse(3) if b[1]~="6,-1" then return 102 end
 ipt=function(x,y) return x,y end
 istr=function(a,b) return tostr(a).."/"..tostr(b) end
 local ok=pcall(iuse,1)
 function mv(e) local p=ipt2(e.x,e.y) e.x+=p.x e.y+=p.y return e end
 function ipt2(x,y) return {x=-x,y=y*2} end
 local e={x=1,y=1} for i=1,300 do e.x=1 e.y=1 mv(e) end if not (e.x==0 and e.y==3) then return 103 end
 ipt2=function(x,y) return setmetatable({},{__index=function(t,k) return k=="x" and 5 or 7 end}) end
 e.x=1 e.y=1 mv(e) if not (e.x==6 and e.y==8) then return 104 end
 function rec(n) if n==0 then return 0 end return 1+rec(n-1) end
 for i=1,300 do if rec(5)~=5 then return 105 end end
 return 1 end)()
