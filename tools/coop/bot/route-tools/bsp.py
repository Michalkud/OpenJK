import struct,sys,zipfile,glob,functools
import os as _os
_ROOT = _os.environ.get("JEDI_COOP_ROOT", _os.path.expanduser("~/jedi-coop"))
BASE=_ROOT + "/xhn11-run/base"
def read_file(name):
    for pk3 in sorted(glob.glob(f"{BASE}/assets*.pk3"), reverse=True):
        with zipfile.ZipFile(pk3) as z:
            lower={n.lower():n for n in z.namelist()}
            if name.lower() in lower: return z.read(lower[name.lower()])
class BSP:
    def __init__(s,mapname):
        d=read_file(f"maps/{mapname}.bsp"); s.ident=d[:4]; s.ver=struct.unpack_from('<i',d,4)[0]
        L=[struct.unpack_from('<ii',d,8+8*i) for i in range(17)]
        def lump(i,fmt):
            o,l=L[i]; sz=struct.calcsize(fmt); return [struct.unpack_from(fmt,d,o+k*sz) for k in range(l//sz)]
        s.shaders=lump(1,'<64sii'); s.planes=lump(2,'<4f'); s.nodes=lump(3,'<9i'); s.leafs=lump(4,'<12i')
        s.leafbrushes=[x[0] for x in lump(6,'<i')]; s.models=lump(7,'<6f4i'); s.brushes=lump(8,'<3i')
        s.sides=lump(9,'<3i' if s.ident==b'RBSP' else '<2i')
        s.bplanes=[]
        for (fs,ns,sh) in s.brushes:
            cont=s.shaders[sh][2]
            s.bplanes.append((cont,[s.planes[s.sides[fs+k][0]] for k in range(ns)]))
    def leaf(s,p):
        n=0
        while n>=0:
            pl=s.planes[s.nodes[n][0]]
            dd=pl[0]*p[0]+pl[1]*p[1]+pl[2]*p[2]-pl[3]
            n=s.nodes[n][1] if dd>=0 else s.nodes[n][2]
        return -n-1
    def solid(s,p,mask=0x11):  # JK2 CONTENTS_SOLID 0x1|CONTENTS_PLAYERCLIP 0x10 (codeJK2/game/surfaceflags.h; 0x10000 there is CONTENTS_OUTSIDE)
        lf=s.leafs[s.leaf(p)]
        for k in range(lf[10],lf[10]+lf[11]):
            cont,pls=s.bplanes[s.leafbrushes[k]]
            if not cont&mask or not pls: continue
            if all(pl[0]*p[0]+pl[1]*p[1]+pl[2]*p[2]-pl[3]<=0 for pl in pls): return True
        return False
    def floor(s,x,y,z,maxdrop=400,step=4):
        """z of the first solid below (x,y,z); None if start solid or nothing"""
        if s.solid((x,y,z)): return None
        zz=z
        while zz>z-maxdrop:
            zz-=step
            if s.solid((x,y,zz)):
                lo,hi=zz,zz+step
                while hi-lo>0.5:
                    m=(lo+hi)/2
                    if s.solid((x,y,m)): lo=m
                    else: hi=m
                return round(hi)
        return None
    def stand(s,x,y,z,maxdrop=400):
        """player origin z when standing below (x,y,z) (origin is 24 above the floor), None if no room"""
        f=s.floor(x,y,z,maxdrop)
        if f is None: return None
        for dx in(-14,0,14):
            for dy in(-14,0,14):
                for dz in(12,30,62):
                    if s.solid((x+dx,y+dy,f+dz)): return None
        return f+24
    def walk(s,a,b,step=8):
        """straight walk a->b at player origins: True if floor continuous (steps<=18, no drops>64) and room"""
        import math
        n=max(1,int(math.dist(a[:2],b[:2])/step)); z=a[2]
        for i in range(n+1):
            x=a[0]+(b[0]-a[0])*i/n; y=a[1]+(b[1]-a[1])*i/n
            st=s.stand(x,y,z+20,maxdrop=120)
            if st is None: return (False,(round(x),round(y),round(z)))
            if st>z+19: return (False,(round(x),round(y),round(z)))
            z=st
        return (True,z)
    def slice(s,x0,x1,y0,y1,z,cell=16,maxdrop=200,ref=None):
        rows=[]
        for y in range(y1,y0-1,-cell):
            row=''
            for x in range(x0,x1+1,cell):
                st=s.stand(x,y,z,maxdrop)
                if st is None: row+='#' if s.solid((x,y,z)) else ' '
                else:
                    h=(st-24-(ref if ref is not None else z-maxdrop))//16
                    row+='0123456789abcdefghijklmnopqrstuvwxyz'[max(0,min(35,int(h)))]
            rows.append(f'{y:6d} '+row)
        print(f'slice z={z} x {x0}..{x1} cell {cell}; digit = floor height in 16s above {ref if ref is not None else z-maxdrop}')
        print('\n'.join(rows))
if __name__=='__main__':
    b=BSP('kejim_post'); print(b.ident,b.ver,len(b.brushes),len(b.planes),len(b.models))
    print('start stand',b.stand(1692,-1692,0), 'node0', b.stand(4416,696,-600), 'solid?',b.solid((1692,-1692,-100)))
def col(b,x,y,z0,z1,step=4):
    out=[];cur=None
    z=z0
    while z<=z1:
        s=b.solid((x,y,z))
        if not s and cur is None: cur=z
        if s and cur is not None: out.append((cur,z-step)); cur=None
        z+=step
    if cur is not None: out.append((cur,z1))
    return out
