# game-faithful vertical + flat-ground horizontal model of a JK2 SP player jump (clientNum 0), for numbers in jump-physics.md
import math
H=[32.,96.,192.,384.]; S=[225.,420.,590.,840.]; G=800.; JV=225.
def run(L, hold_ms, dt_ms=8, push0=True, d3=True, fp=100, speed=250., land_dz=0.0, srv=50, holdmode='ms', maxt=4000):
    dt=dt_ms/1000.
    z=0.; vz=0.; ground=True; jumping=False; jheld=False; lev=False; zs=0.; t=0; apex=0.; fjc=0
    x=0.; deb=-1; drains=0; held_ms=0; first=True
    while t<maxt:
        lt=(t//srv)*srv            # level.time (server frames)
        up = 127 if (t<hold_ms or first) else 0
        # WP_ForcePowersUpdate (before Pmove)
        if lev:
            fju = (not ground) and jumping and vz>0 and L>0
            if fju and up>10:
                if deb<lt: fp=max(0,fp-5); deb=lt+100; drains+=1
                fjc=1
            else: lev=False
        if up<10: jheld=False
        if ground and up>=10 and not jheld:
            vz=JV; zs=z; jumping=True; jheld=True; ground=False; first=False
            if push0 and L>0:
                vz=(H[L]-0)/H[L]*S[L]/10+JV
        elif not ground:
            if jumping and vz>0 and L>0 and jheld and not (fjc and not lev):
                cur=z-zs
                if (cur<=H[0] or (fp>0 and up>=10)) and cur<H[L]:
                    if cur>H[0] and not lev: lev=True
                    vz=(H[L]-cur)/H[L]*S[L]/10+JV
                elif cur>H[0] and cur<H[L]-H[0]: vz=min(vz,JV)
                else: vz=0.
            if d3 and L>0 and vz>0 and (z-zs+vz*dt)>=H[L]: vz=0.
        else:
            first=False
        if up>=10 and not ground: held_ms+=dt_ms
        # slide with gravity
        if not ground:
            ve=vz-G*dt; nz=z+(vz+ve)/2*dt; vz=ve
            x+=speed*dt
            if vz<0 and nz<=land_dz:
                # landing: fraction of frame
                return dict(apex=apex, x=x, t=t+dt_ms, vland=-ve, drains=drains, fp=fp)
            z=nz; apex=max(apex,z)
        t+=dt_ms
    return dict(apex=apex,x=x,t=t,vland=-vz,drains=drains,fp=fp)
if __name__=='__main__':
    import sys
    for dt in (8,16,64):
        print('dt',dt)
        for L in range(4):
            tap_g=run(L,0,dt); tap_s=run(L,0,dt,push0=False,d3=False)
            full_g=run(L,5000,dt); full_s=run(L,5000,dt,push0=False,d3=False)
            print(f" L{L} tap apex game {tap_g['apex']:.1f} sim {tap_s['apex']:.1f} | full apex game {full_g['apex']:.1f} sim {full_s['apex']:.1f}"
                  f" | full x@250 game {full_g['x']:.0f} sim {full_s['x']:.0f} t {full_g['t']} / {full_s['t']} | tap x game {tap_g['x']:.0f} sim {tap_s['x']:.0f}"
                  f" | drains {full_g['drains']} fp_left {full_g['fp']} vland {full_g['vland']:.0f}")
