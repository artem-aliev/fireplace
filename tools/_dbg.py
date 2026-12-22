import sys
sys.path.insert(0, r"experiments/stage4-final/tools")
from proj import *
c = Cam()
print("eye", c.eye)
for r in c.base: print(r)
p0 = xform((0,0,0), c.base); print("p0", p0)
for r in c.wvp: print(r)
v = xform((0,0,0), look_at_rh((0,0,1.1),(0,0,0)))
print("view of origin", v)
p = xform((0,0,0), perspective_fov_rh(31,16/9,0.02,20)); print("proj origin", p)
