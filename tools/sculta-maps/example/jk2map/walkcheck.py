"""Which rooms can a JK2 player (30 units wide, 18 step, 64 tall) reach from the start, over the clip brushes
in build/fs/base/maps/falcon.map? Prints each viewer viewpoint reachable or not and writes build/walk.png.
Step 1 of checking a map: then test in the game with hidden-game.sh."""
import re, math, collections, sys
from PIL import Image, ImageDraw, ImageFilter
import numpy as np
import os
base=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..') + '/'
text=open(base+'jk2map/build/fs/base/maps/falcon.map').read()
world=text[:text.index('"classname" "misc_model"')]
C=3.0; X0,Y0=-1950,-1650; W,H=1300,1300
img=Image.new('L',(W,H),0); d=ImageDraw.Draw(img)
def hull(p):
    p=sorted(set(p))
    if len(p)<3: return p
    cr=lambda o,a,b:(a[0]-o[0])*(b[1]-o[1])-(a[1]-o[1])*(b[0]-o[0])
    lo,up=[],[]
    for q in p:
        while len(lo)>1 and cr(lo[-2],lo[-1],q)<=0: lo.pop()
        lo.append(q)
    for q in reversed(p):
        while len(up)>1 and cr(up[-2],up[-1],q)<=0: up.pop()
        up.append(q)
    return lo[:-1]+up[:-1]
for brush in re.findall(r'\{\n((?:\(.*\n)+)\}',world):
    if 'system/clip' not in brush: continue
    pts=[tuple(map(float,m.split())) for m in re.findall(r'\( ([^()]+) \)',brush)]
    z=[p[2] for p in pts]
    if max(z)<=18 or min(z)>=64: continue
    poly=hull([((p[0]-X0)/C,(p[1]-Y0)/C) for p in pts])
    if len(poly)>=2: d.polygon(poly,fill=255,outline=255) if len(poly)>2 else d.line(poly,fill=255)
r=int(15/C)
grid=np.array(img.filter(ImageFilter.MaxFilter(2*r+1)))>0
K,S=64/1.8*1.5,0.022
def cell(px,py): return int(((px-800)*S*K-X0)/C), int((-(py-1450)*S*K-Y0)/C)
def free_near(x,y,rad=6):
    for k in range(rad):
        for dx in range(-k,k+1):
            for dy in range(-k,k+1):
                if not grid[y+dy,x+dx]: return x+dx,y+dy
sx,sy=free_near(*cell(470,1215))
seen=np.zeros_like(grid); seen[sy,sx]=1; q=collections.deque([(sx,sy)])
while q:
    x,y=q.popleft()
    for nx,ny in ((x+1,y),(x-1,y),(x,y+1),(x,y-1)):
        if 0<=nx<W and 0<=ny<H and not grid[ny,nx] and not seen[ny,nx]: seen[ny,nx]=1; q.append((nx,ny))
html=open(base+'index.html').read()
for num,name,px,py in re.findall(r"\[([\d.]+), '([^']+)', ([\d.]+), ([\d.]+), [\d.]+, [\d.]+",html):
    if num=='4.5': continue
    x,y=cell(float(px),float(py))
    near=seen[y-8:y+9,x-8:x+9].any()      # within half a metre
    print(num,name,'reachable' if near else 'NOT reachable')
x,y=cell(800,1355); print('ladder (use key)', 'reachable' if seen[y-14:y+15,x-14:x+15].any() else 'NOT reachable')
rgb=Image.fromarray(np.where(seen,160,np.where(grid,255,0)).astype(np.uint8)).transpose(Image.FLIP_TOP_BOTTOM)
rgb.save(base + 'jk2map/build/walk.png')
