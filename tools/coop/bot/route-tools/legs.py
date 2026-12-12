import path,sys,json,time
legs=json.loads(sys.argv[1])
for a,b in legs:
    t=time.time()
    r,d=path.leg(tuple(a),tuple(b),maxdrop=170)
    print(a,'->',b,':',d, r if r is None else [list(map(round,p)) for p in r], f'{time.time()-t:.0f}s',flush=True)
