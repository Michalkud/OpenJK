import bsp,math,heapq,sys,functools
B=bsp.BSP('kejim_post')
G=16
@functools.lru_cache(maxsize=None)
def st(ix,iy,zq):
    # standing origin z near height zq*8 at grid cell; search from a bit above
    return B.stand(ix*G,iy*G,zq*8+20,maxdrop=170)
def snap(p):
    ix,iy=round(p[0]/G),round(p[1]/G)
    z=B.stand(ix*G,iy*G,p[2]+20,maxdrop=120)
    return (ix,iy,z)
def path(a,b,maxdrop=140,margin=600,limit=60000):
    s=snap(a); t=snap(b)
    if s[2] is None or t[2] is None: return None,f'no stand at {"start" if s[2] is None else "goal"} {s} {t}'
    lo=[min(a[i],b[i])-margin for i in range(2)]; hi=[max(a[i],b[i])+margin for i in range(2)]
    pq=[(0,0,s)]; best={s[:2]+(round(s[2]/24),):0}; prev={}
    n=0
    while pq:
        _,d,c=heapq.heappop(pq); n+=1
        if n>limit: return None,'limit'
        if c[0]==t[0] and c[1]==t[1] and abs(c[2]-t[2])<30:
            out=[c]
            while c in prev: c=prev[c]; out.append(c)
            out.reverse(); return [(x*G,y*G,z) for x,y,z in out],d
        for dx,dy in((1,0),(-1,0),(0,1),(0,-1),(1,1),(1,-1),(-1,1),(-1,-1)):
            nx,ny=c[0]+dx,c[1]+dy
            if not(lo[0]<=nx*G<=hi[0] and lo[1]<=ny*G<=hi[1]): continue
            z=B.stand(nx*G,ny*G,c[2]+20,maxdrop=maxdrop+20)
            if z is None or z>c[2]+18 or z<c[2]-maxdrop: continue
            # midpoint check
            mz=B.stand((c[0]+nx)*G/2,(c[1]+ny)*G/2,c[2]+20,maxdrop=maxdrop+20)
            if mz is None: continue
            if dx and dy and (B.stand(nx*G,c[1]*G,c[2]+20,maxdrop+20) is None or B.stand(c[0]*G,ny*G,c[2]+20,maxdrop+20) is None): continue
            nd=d+math.hypot(dx,dy)*G+(0 if z>=c[2]-20 else 40)
            # prefer staying off walls: penalty when a neighbor 24 away is not standable
            k=(nx,ny,round(z/24))
            if k not in best or nd<best[k]:
                best[k]=nd; node=(nx,ny,z); prev[node]=c; heapq.heappush(pq,(nd+math.hypot((t[0]-nx)*G,(t[1]-ny)*G),nd,node))
    return None,'no path'
def simplify(pts):
    out=[pts[0]]; i=0
    while i<len(pts)-1:
        j=len(pts)-1
        while j>i+1:
            ok,_=B.walk(pts[i],pts[j])
            if ok and abs(pts[i][2]-pts[j][2])<60 and math.dist(pts[i][:2],pts[j][:2])<700:
                # also the two side lines (bot width)
                break
            j-=1
        out.append(pts[j]); i=j
    return out
def leg(a,b,**kw):
    p,d=path(a,b,**kw)
    if p is None: return None,d
    return simplify(p),round(d)
if __name__=='__main__':
    import json
    pts=json.loads(sys.argv[1])
    for i in range(len(pts)-1):
        r,d=leg(pts[i],pts[i+1])
        print(pts[i],'->',pts[i+1],':',d, r if r is None else [list(map(round,p)) for p in r])
