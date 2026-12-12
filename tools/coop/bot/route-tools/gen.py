import json,sys,math
DEV = '--final' not in sys.argv
WHEELS='guest' if '--guest-wheels' in sys.argv else 'host'
PANELS='guest' if '--guest-panels' in sys.argv else 'host'
S=[]
SEC={}
CP={'C':('after the tower',(-416,-176,24),(-192,-304,24)),'D':('bottom of the big lift',(944,-480,-616),(944,-420,-616)),
 'E':('hall after the booth',(2304,-480,-616),(2304,-400,-616)),'F':('main floor after the cellar',(3200,-112,-616),(3200,-180,-616)),
 'G':('core room, core lowered',(4416,740,-616),(4296,576,-616))}
def section(n):
    SEC[n]=len(S)
    if '--checkpoints' in sys.argv and n in CP:
        S.append(dict(do='checkpoint',name=n,text='checkpoint: '+CP[n][0],at={'host':list(CP[n][1]),'guest':list(CP[n][2])}))
def add(**k):
    if DEV or k.pop('opt',False) or k.get('do')=='goto': k['optional']=True
    k.pop('opt',None)
    S.append(k)
def goto(who,at,text,r=40,t=30,**k):
    if 'landing pad' not in text: t=min(t,14)
    add(do='goto',who=who,at=list(at),radius=r,timeout=t,text=text,**k)
def use(who,at,look,text,until=None,fallback=None,r=12,after=0.4,ut=6,t=20,**k):
    d=dict(do='use',who=who,at=list(at),look=list(look),radius=r,after=after,timeout=t,text=text)
    if until: d['until']=until; d['until_timeout']=ut
    if fallback: d['fallback']=fallback
    add(**d,**k)
def wait(text,until=None,seconds=None,t=30,**k):
    d=dict(do='wait',text=text)
    if seconds is not None: d['seconds']=seconds
    else: d['until']=until; d['timeout']=t
    add(**d,**k)
HY='--hybrid' in sys.argv
def hop(who,at,text,r=24,t=10,**k):
    """hybrid: a planned jump; otherwise a walk"""
    if HY: add(do='jump',who=who,at=list(at),text=text+' (planned jump)')
    else: goto(who,at,text,r=r,t=t,**k)
def con(who,cmd,text,after=0.3): add(do='console',who=who,cmd=cmd,after=after,text=text)
def fire(target,unless,text,t=3,after=1.0): add(do='fire',target=target,unless=unless,timeout=t,after=after,text=text)
def ent(num,cls=None,**k):
    d=dict(type='ent',num=num,**k)
    if cls: d['classname']=cls
    return d
gone=lambda n,c: ent(n,c,gone=True)
spent=lambda n: ent(n,'trigger_once',contents=0)
def pair(hp,gp,text,r=40,t=30,**k):
    con('guest',f'bot_goto {gp[0]} {gp[1]} {gp[2]} {r}',f'Jan: {text}',after=0.1)
    goto('host',hp,f'Kyle: {text}',r=r,t=t,**k)
    goto('guest',gp,f'Jan: {text}',r=r,t=t,**k)
def trail(points,text,r=24,t=20,last_guest=None):
    """both along one line, Jan one point behind Kyle"""
    for i,p in enumerate(points):
        if i>0:
            q=points[i-1]; con('guest',f'bot_goto {q[0]} {q[1]} {q[2]} {r}',f'Jan: {text}',after=0.1)
        goto('host',p,f'Kyle: {text}',r=r,t=t)
        if i>0: goto('guest',points[i-1],f'Jan: {text}',r=r,t=t)
    if last_guest: goto('guest',last_guest,f'Jan: {text}',r=r,t=t)
def nudge(who,p,text,secs=1.5,r=20):
    con(who,f'bot_goto {p[0]} {p[1]} {p[2]} {r}',text,after=secs)
dead=lambda w=700: {'type':'enemies_dead','within':w}

# ---------------- A: intro and the yard
section('A')
wait('intro cutscene over',{'type':'camera_off'},t=90)
pair((1008,-1696,-40),(1008,-1760,-40),'across the landing pad',r=50,t=20)
pair((480,-1728,-40),(480,-1790,-40),'across the landing pad',r=50,t=20)
pair((-160,-1696,-40),(-100,-1760,-40),'to the ramp',r=50,t=20)
pair((-232,-1500,-40),(-280,-1520,-40),'to the ramp',r=30,t=20)
pair((-232,-1240,16),(-290,-1240,16),'up the ramp',r=30,t=20)
pair((-160,-1008,16),(-290,-1000,24),'into the yard',r=40,t=20)
pair((-160,-608,24),(-290,-640,24),'into the yard, fighting the guards',r=50,t=20)
wait('yard guards dead',dead(1000),t=12,opt=True)
con('guest','bot_goto 232 -488 24 60','Jan to the big door',after=0.1)
goto('host',(-128,-96,24),'Kyle sweeps the north of the yard',r=60,t=20)
goto('guest',(232,-488,24),'Jan to the big door',r=60,t=20)
wait('yard guards dead',dead(1000),t=12,opt=True)
TOWER_DOOR=ent(376,'func_door',**{'from':[224,304,64],'by':20})
wait('seven guards dead: Jan tries the big door, the tower door opens',TOWER_DOOR,t=40,opt=True)
fire('run_check_door',TOWER_DOOR,'the guard counter did not run the big-door scene',t=1,after=1)
wait('the tower door opens',TOWER_DOOR,t=40)

# ---------------- B: the tower (Kyle), Jan holds the yard
section('B')
con('guest','bot_goto -192 -304 24 60','Jan holds the yard',after=0.1)
goto('host',(-128,296,24),'Kyle around the tower',r=40,t=20)
goto('host',(224,424,28),'Kyle to the tower door',r=40,t=20)
goto('host',(224,256,24),'into the tower',r=30,t=15)
goto('host',(448,160,24),'through the inner door',r=30,t=15)
goto('host',(448,-10,24),'to the tower lift',r=24,t=15)
ELEV=[448,-128,-4]
use('host',(448,-188,24),(448,-232,44),'press the lift button (ground floor)',until=ent(319,'func_static',**{'from':ELEV,'by':150}),fallback='floor2',after=0.2,ut=4)
goto('host',(224,-128,344),'off the lift at the top, through the door',r=40,t=6)
goto('host',(224,100,344),'along the upper walkway',r=30,t=15)
use('host',(296,164,354),(330,164,366),'press the pedestal button',until=ent(83,'func_static',**{'from':[288,160,324],'by':80}),fallback='tower_run',after=0.2,ut=4)
goto('host',(208,160,488),'off the pedestal on the control deck',r=24,t=5)
goto('host',(192,272,488),'around the deck',r=24,t=10)
goto('host',(80,288,496),'around the deck',r=24,t=10)
goto('host',(-16,208,496),'to the defence console',r=20,t=10)
use('host',(-32,160,496),(-64,160,480),'switch the perimeter defence on',until={'type':'camera_on'},fallback='run_perimeter_defense',ut=5)
wait('perimeter defence cutscene over',{'type':'camera_off'},t=60)
goto('host',(-16,208,496),'back around the deck',r=24,t=10)
goto('host',(80,288,496),'back around the deck',r=24,t=10)
goto('host',(192,272,488),'back around the deck',r=24,t=10)
goto('host',(226,170,488),'to the pedestal shaft',r=16,t=10)
hop('host',(224,-60,344),'down the pedestal shaft to the walkway door (the bot cannot drop into the shaft: it jumps there)',r=20,t=3)
wait('settle',seconds=1.5)
goto('host',(250,-128,344),'to the lift door',r=24,t=10)
use('host',(308,-172,344),(308,-200,356),'call the lift (top floor)',until=ent(319,'func_static',**{'from':ELEV,'by':150}),fallback='floor3',after=0.2,ut=4)
goto('host',(448,-128,344),'onto the lift',r=40,t=5)
wait('the lift is back at the ground floor',ent(319,'func_static',at=ELEV,within=12),t=12)
goto('host',(448,60,24),'step off',r=30,t=5)
goto('host',(448,160,24),'out of the tower',r=30,t=15)
goto('host',(224,256,24),'out of the tower',r=30,t=15)
goto('host',(224,424,28),'out of the tower door',r=40,t=15)
goto('host',(-128,296,24),'back around the tower',r=40,t=20)

# ---------------- C: the gun, the big door, the big lift
section('C')
goto('host',(-416,-176,24),'Kyle to the perimeter gun',r=50,t=30)
wait('nobody near the gun',dead(500),t=20,opt=True)
use('host',(-494,-368,32),(-552,-368,44),'Kyle mounts the perimeter gun',r=14,after=0.6)
BIGDOOR=gone(321,'func_breakable')
con('host','bot_look 416 -480 110','aim the gun at the big door')
con('host','bot_tap attack 5000','fire at the big door')
wait('the big door breaks',BIGDOOR,t=8,opt=True)
con('host','bot_look off','stop aiming')
con('host','bot_tap jump 250','Kyle leaves the gun',after=0.8)
fire('run_enter_lift',BIGDOOR,'the gun did not break the big door: its script is started directly',t=1)
goto('host',(-440,-300,24),'Kyle away from the gun',r=30,t=10)
goto('host',(-192,-304,24),'Kyle across the yard',r=40,t=15)
pair((232,-440,24),(232,-530,24),'to the broken door',r=40,t=20)
LIFT_TOP=[728,-480,-12]; LIFT_BOTTOM=[728,-480,-640]
pair((760,-420,18),(700,-540,18),'onto the big lift',r=60,t=10)
wait('the big lift reaches the bottom',ent(324,'func_door',at=LIFT_BOTTOM,within=30),t=30)
pair((944,-440,-616),(944,-520,-616),'step off at the bottom',r=24,t=6)

# ---------------- D: bottom of the lift, the tunnel, the generator, the control booth
section('D')
use('guest',(944,-562,-616),(1000,-562,-600),'Jan presses the hall door switch',until=ent(345,'func_door',**{'from':[1000,-480,-572],'by':40}),fallback='lowlife',after=0.2)
goto('guest',(1040,-480,-616),'Jan through the hall door',r=24,t=5)
goto('guest',(1088,-480,-616),'Jan into the hall',r=30,t=10)
wait('the lift goes back up',ent(324,'func_door',at=LIFT_TOP,within=300),t=40)
nudge('host',(850,-480,-616),'Kyle steps off the ledge into the lift pit',secs=2.0)
goto('host',(864,-480,-736),'Kyle in the lift pit',r=30,t=8)
goto('host',(992,-480,-760),'through the pit door into the tunnel',r=24,t=15)
goto('host',(992,-1024,-760),'south along the tunnel',r=30,t=25)
goto('host',(1340,-1024,-760),'to the generator switch',r=24,t=15)
use('host',(1376,-1024,-760),(1376,-980,-730),'switch the generator off',until=spent(312),fallback='t312',ut=4)
goto('host',(992,-1024,-760),'back along the tunnel',r=30,t=20)
goto('host',(992,-480,-760),'north along the tunnel',r=30,t=25)
goto('host',(992,60,-760),'to the generator room',r=24,t=25)
if HY: hop('host',(800,96,-760),'past the generator to the small lift')
else:
    goto('host',(944,236,-751),'past the generator',r=20,t=10)
    goto('host',(868,226,-751),'past the generator',r=20,t=10)
    goto('host',(800,96,-751),'to the small lift',r=20,t=10)
goto('host',(800,36,-750),'onto the small lift',r=14,t=10)
wait('the small lift goes up',ent(314,'func_door',**{'from':[800,32,-780],'by':250}),t=10)
goto('host',(800,-40,-472),'step off at the top',r=24,t=4)
goto('host',(944,-96,-432),'across the loft',r=24,t=15)
goto('host',(1008,-110,-424),'to the grate over the booth',r=16,t=15)
con('host','bot_fight 0','hold fire for the grate')
con('host','bot_look 1008 -172 -452','aim at the grate')
con('host','bot_tap attack 1500','shoot the grate')
wait('the grate breaks',gone(315,'func_breakable'),t=4,opt=True)
con('host','bot_look off','stop aiming')
con('host','bot_fight 1','fight again')
nudge('host',(1008,-190,-424),'step into the hole',secs=1.5)
goto('host',(1008,-192,-591),'in the control booth',r=30,t=6)
wait('booth clear',dead(350),t=15,opt=True)
con('host','bot_fight 0','hold fire for the switches')
for name,x,num in (('2',1256,356),('3',1208,358),('4',1160,350),('1',1304,344)):
    if HY: hop('host',(x,-252,-591),f'to door switch {name}')
    use('host',(x,-252,-591),(x,-300,-591),f'door switch {name}',until=ent(num,'func_door',flag_clear=16),fallback=f'tripmine_door{name}_switch',ut=4,r=8,after=0.6)
con('host','bot_fight 1','fight again')
goto('guest',(1616,-480,-616),'Jan along the hall',r=40,t=30)
hop('host',(1568,-256,-616),'Kyle out of the booth',r=30,t=20)
goto('host',(1616,-420,-616),'Kyle through door 2',r=30,t=20)
pair((2000,-440,-616),(2000,-520,-616),'east along the hall',r=40,t=20)

# ---------------- E: the warehouse, the cargo lift, the security panels
section('E')
pair((2304,-440,-616),(2250,-520,-616),'through door 3',r=40,t=30)
pair((2272,-728,-616),(2330,-680,-616),'south',r=40,t=30)
pair((2304,-1056,-616),(2360,-1000,-616),'south to the warehouse',r=40,t=30)
pair((2672,-1056,-616),(2672,-1120,-616),'across the warehouse',r=40,t=40)
pair((2848,-1112,-616),(2880,-1050,-616),'across the warehouse',r=40,t=40)
wait('warehouse clear',dead(500),t=20,opt=True)
CARGO=[3144,-1248,-648]; CARGO_DOWN=[3144,-1248,-828]
goto('host',(3090,-1190,-618),'Kyle onto the cargo lift',r=30,t=15)
con('guest','bot_fight 0','hold fire for the button')
use('guest',(2904,-1176,-616),(2904,-1230,-604),'Jan presses the cargo lift button',until=ent(309,'func_static',**{'from':CARGO,'by':20}),fallback='ce1',after=0.1,ut=4)
con('guest','bot_fight 1','fight again',after=0.1)
wait('the cargo lift is down',ent(309,'func_static',at=CARGO_DOWN,within=12),t=6)
con('guest','bot_goto 2992 -512 -616 40','Jan goes ahead on the main floor',after=0.1)
W=-808
for p in [(2960,-1168,W),(2740,-1168,W),(2720,-896,W),(2736,-640,W),(2832,-592,W),(2864,-496,W),(2960,-415,W),(3110,-415,W)]:
    if not HY: goto('host',p,'Kyle through the west cellar',r=24,t=10)
hop('host',(3250,-415,W),'Kyle through the west cellar and the low door (needs crouching: the bot cannot)',r=16,t=5)
wait('settle',seconds=1.5)
goto('host',(3400,-420,W),'Kyle into the east cellar',r=24,t=8)
goto('host',(3500,-530,-872),'Kyle down into the middle of the cellar',r=30,t=6)
goto('host',(3500,-900,-872),'Kyle across the middle',r=30,t=10)
goto('host',(3700,-910,W),'Kyle up the east steps',r=24,t=10)
con('host','bot_fight 0','hold fire for the panel')
use('host',(3758,-808,W),(3792,-808,-796),'Kyle switches the red security door',until=ent(371,'func_door',flag_clear=16),fallback='toggle_panel2_on',ut=4,r=8,after=0.6)
con('host','bot_fight 1','fight again')
goto('host',(3760,-608,W),'Kyle back north',r=24,t=10)
goto('host',(3700,-420,W),'Kyle back north',r=24,t=8)
goto('host',(3540,-410,W),'Kyle back north',r=24,t=8)
goto('host',(3520,-250,W),'Kyle through the north doors',r=24,t=10)
goto('host',(3520,-144,W),'Kyle to the force field',r=24,t=10)
FIELD=ent(255,'func_wall',contents=0)
con('host','bot_fight 0','hold fire for the switch')
use('host',(3428,-97,W),(3390,-97,-790),'Kyle switches the force field off',until=FIELD,fallback='generator_force_field',ut=4,r=8,after=0.6)
con('host','bot_fight 1','fight again',after=1.0)
for p in [(3520,60,-800),(3472,272,-760),(3232,288,-704),(3184,272,-688),(3152,64,-632),(3136,32,-616),(3200,-112,-616)]:
    if not HY: goto('host',p,'Kyle up the ramp to the main floor',r=24,t=10)
if HY: hop('host',(3200,-112,-616),'Kyle up the ramp to the main floor')
for p in [(2992,-512,-616),(3152,-256,-616),(3200,-180,-616)]:
    goto('guest',p,'Jan north to Kyle',r=40,t=12)

# ---------------- F: to the core, the red door, the control lift, the catwalk
section('F')
pair((3888,-112,-616),(3800,-112,-616),'east along the south hall',r=40,t=40)
pair((4416,-144,-616),(4350,-110,-616),'east',r=40,t=30)
pair((4416,456,-616),(4416,380,-616),'north to the core room',r=40,t=30)
con('guest','bot_goto 4500 540 -616 30','Jan stays in the core room',after=0.1)
for p in [(4336,544,-616),(4352,640,-616),(4416,736,-616)]:
    goto('host',p,'Kyle around the core',r=24,t=10)
goto('host',(4384,1248,-616),'Kyle north',r=40,t=30)
goto('host',(4032,1472,-616),'to the red door',r=40,t=30)
goto('host',(4032,1664,-616),'through the red door',r=40,t=20)
goto('host',(3776,1728,-584),'west',r=40,t=20)
goto('host',(3728,1424,-528),'south up the steps',r=30,t=20)
goto('host',(3504,1296,-488),'to the control lift',r=30,t=20)
CONEL=[3584,1152,-516]
goto('host',(3584,1152,-486),'onto the control lift',r=24,t=15)
CON_UP=ent(140,'func_static',**{'from':CONEL,'by':115})
wait('the control lift goes up',CON_UP,t=8,opt=True)
fire('conr_run',CON_UP,'the control lift did not start',t=1,after=1.5)
goto('host',(3700,1152,-360),'off the control lift at the top',r=30,t=4)
goto('host',(4000,930,-360),'to the shield switch',r=30,t=20)
con('host','bot_fight 0','hold fire for the switch')
use('host',(4032,914,-360),(4132,814,-356),'switch the core control shield off',until=spent(274),fallback='core_control_shield',ut=4)
con('host','bot_fight 1','fight again')
for p in ((3856,800),(3824,624),(3872,320),(4032,112),(4256,16)):
    goto('host',(p[0],p[1],-360),'along the catwalk',r=24,t=20)
con('host','bot_fight 0','hold fire for the switch')
use('host',(4416,-14,-360),(4416,-70,-336),'lower the chamber core',until=spent(277),fallback='run_lower_core',ut=4)
con('host','bot_fight 1','fight again')
for p in ((4256,16),(4032,112),(3872,320),(3824,624),(3856,800),(3808,1152)):
    goto('host',(p[0],p[1],-360),'back along the catwalk',r=24,t=20)
con('host','bot_fight 0','hold fire for the button')
use('host',(3740,1180,-360),(3740,1240,-330),'call the control lift',until=CON_UP,fallback='conr_run',after=0.1,ut=5)
con('host','bot_fight 1','fight again',after=0.1)
goto('host',(3584,1152,-358),'onto the control lift',r=24,t=4)
wait('the control lift is down',ent(140,'func_static',at=CONEL,within=10),t=10)
goto('host',(3490,1180,-488),'step off',r=24,t=5)
goto('host',(3504,1296,-488),'back',r=30,t=15)
goto('host',(3728,1424,-528),'back',r=30,t=20)
goto('host',(3776,1728,-584),'back',r=40,t=20)
goto('host',(4032,1664,-616),'back to the red door',r=40,t=20)
goto('host',(4032,1472,-616),'through the red door',r=40,t=20)
goto('host',(4384,1248,-616),'back',r=40,t=30)
goto('host',(4416,740,-616),'into the core room',r=40,t=30)

# ---------------- G: the codes (Jan), then the exit
section('G')
trg={'r1':((4382,515),60,821),'r2':((4416,507),90,823),'r3':((4449,516),120,822),'g1':((4476,543),150,817),'g2':((4483,576),180,46),'g3':((4475,608),210,818),'b1':((4448,636),240,819),'b2':((4416,645),270,45),'b3':((4383,636),300,820)}
presses={'r1':0,'r2':1,'r3':3,'g1':2,'g2':3,'g3':2,'b1':1,'b2':2,'b3':1}
goto('guest',(4296,576,-616),'Jan in the core room',r=40,t=30)
wait('core room clear',dead(600),t=15,opt=True)
con('both','bot_fight 0','hold fire for the code panels')
for k in ('r2','r3','g1','g2','g3','b1','b2','b3'):
    (c,a,num)=trg[k]
    x=c[0]-14*math.cos(math.radians(a)); y=c[1]-14*math.sin(math.radians(a))
    if presses[k]:
        hop(WHEELS,(round(x),round(y),-616),f'to code wheel {k}',r=8,t=6)
        wait('settle',seconds=0.8)
    for i in range(presses[k]):
        use(WHEELS,(round(x),round(y),-616),(4416,576,-600),f'code wheel {k}, press {i+1} of {presses[k]}',r=8,after=0.5)
goto(WHEELS,(4416,740,-616),'away from the pedestal',r=30,t=10)
panels=(('red',556,239),('green',576,494),('blue',596,492))
for name,y,num in panels:
    use(PANELS,(4342,y,-616),(4376,y,-606),f'enter the {name} code',until=gone(num,'func_usable'),r=10,ut=3,opt=True)
con('both','bot_fight 1','fight again')
EXIT_OPEN=ent(237,'func_door',flag_clear=16)
fire('run_extend_exit_ramp',EXIT_OPEN,'the codes did not open the exit: ramp fired directly',t=6)
fire('exit_force_field',EXIT_OPEN,'the codes did not open the exit: force field fired directly',t=1)
fire('exit_door',EXIT_OPEN,'the codes did not open the exit: door unlocked directly',t=1)
wait('the ramp extends',seconds=4)
pair((4520,600,-616),(4520,540,-616),'to the ramp',r=30,t=20)
pair((4900,600,-622),(4760,560,-622),'over the ramp',r=40,t=15)
goto('host',(5130,576,-616),'Kyle to the exit door',r=24,t=10)
S.append(dict(do='exit',at=[5271,576,-610],radius=40,timeout=40,text='over the ramp into the exit'))
def tp(who,p): return dict(do='console',who=who,cmd=f'setviewpos {p[0]} {p[1]} {p[2]+8} 0',after=0.5,text=f'TEST PRELUDE: {who} jumps to {p}')
def hu(t,after=0.5): return dict(do='console',who='host',cmd=f'use {t}',after=after,text=f'TEST PRELUDE: fire {t}')
PRE={'C':[tp('host',(-416,-176,24)),tp('guest',(-192,-304,24)),hu('run_perimeter_defense',2),dict(do='wait',until={'type':'camera_off'},timeout=40,text='prelude cutscene')],
 'D':[tp('host',(944,-480,-616)),tp('guest',(944,-420,-616))],
 'E':[tp('host',(2304,-480,-616)),tp('guest',(2304,-400,-616))],
 'F':[tp('host',(2848,-1112,-616)),tp('guest',(2800,-1060,-616)),hu('toggle_panel1_on'),hu('toggle_panel2_on')],
 'G':[tp('host',(4416,704,-616)),tp('guest',(4296,576,-616)),hu('core_control_shield'),hu('run_lower_core',7)]}
frm=[a.split('=')[1] for a in sys.argv if a.startswith('--from=')]
upto=[a.split('=')[1] for a in sys.argv if a.startswith('--upto=')]
if upto: S=S[:SEC[upto[0]]]
if frm: S=[dict(do='wait',until={'type':'camera_off'},timeout=60,text='intro cutscene over')]+PRE[frm[0]]+S[SEC[frm[0]]:]
route={'map':'kejim_post','steps':S}
out=sys.argv[1]
json.dump(route,open(out,'w'),indent=1)
print(len(S),'steps ->',out)
