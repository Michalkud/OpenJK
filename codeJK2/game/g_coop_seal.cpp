// coop: a trap that shuts the way behind the players fires only once both are past it (issue #7, coop_seal.h).
//
// Host only. Touch_Multi asks G_CoopSealHold before it sets a trigger_once / trigger_multiple off for a player. When
// the trigger's targets would now turn on a blocker across the way (a field, a wall, a laser, a toggle door closing)
// and the other player stands on the far side of it, the touch is held: the player who touched it gets a hint
// ("Cekam na partnera - musite projit oba") every few seconds and G_CoopSealFrame fires the trigger, with that player
// as its activator, once both players are past every blocker. It fires as in single player when the other player is
// dead or not in the level, while a cutscene plays, after coop_bothCrossWait seconds and on coop_crossnow.
// coop_bothCross 0 turns the rule off. Holds are not saved: after a load the trigger is still unfired and the next
// touch holds it again.
#include "g_local.h"
#include "g_functions.h"
#include "g_icarus.h"
#include "../../code/coop/coop_seal.h"
#include "../icarus/interpreter.h"

static_assert( ID_USE == COOP_SEAL_IBI_USE && ID_RUN == COOP_SEAL_IBI_RUN && ID_CAMERA == COOP_SEAL_IBI_CAMERA,
	"coop_seal.h reads ICARUS block ids by number" );

extern bool		in_camera;
extern int		ICARUS_GetScript( const char *name, char **buf );
extern void		multi_trigger( gentity_t *ent, gentity_t *activator );

#define COOP_SEAL_HOLDS		4
#define COOP_SEAL_NAMES		48		// targetnames followed from one trigger
#define COOP_SEAL_SCRIPTS	16		// scripts read on the way
#define COOP_SEAL_CANDS		16		// entities its uses reach that could shut the way
#define COOP_SEAL_TEXT		"Cekam na partnera - musite projit oba"

typedef enum { COOP_SEAL_BY_USE, COOP_SEAL_BY_ACTIVATE } coopSealHow_t;

typedef struct {
	const char	*target;			// the trigger's target when it was read (a reused slot reads again)
	int			computed;
	int			cutscene;			// a script on the way has a camera command
	int			listed;				// CoopSeal_Listed
	int			numCands;
	short		cand[COOP_SEAL_CANDS];
	byte		how[COOP_SEAL_CANDS];
} coopSealChain_t;

typedef struct {
	int			active;
	int			trigger;
	int			first;				// the player who touched it (0 host, 1 guest)
	int			since;
	int			lastHint;
	int			partnerTouched;
	int			numSeals;
	int			sealEnt[COOP_SEAL_MAX];
	coopSeal_t	seals[COOP_SEAL_MAX];
} coopSealHold_t;

static coopSealChain_t	g_coopSealChain[MAX_GENTITIES];
static coopSealHold_t	g_coopSealHolds[COOP_SEAL_HOLDS];
static int				g_coopSealReleasing = -1;	// G_CoopSealFrame fires this trigger now: no hold
static qboolean			g_coopSealOverride;
static cvar_t			*coop_bothCross;
static cvar_t			*coop_bothCrossWait;

void G_CoopSealInit( void ) {
	memset( g_coopSealChain, 0, sizeof( g_coopSealChain ) );
	memset( g_coopSealHolds, 0, sizeof( g_coopSealHolds ) );
	g_coopSealReleasing = -1;
	g_coopSealOverride = qfalse;
	coop_bothCross = gi.cvar( "coop_bothCross", "1", CVAR_ARCHIVE );
	coop_bothCrossWait = gi.cvar( "coop_bothCrossWait", "60", CVAR_ARCHIVE );
}

static const char *G_CoopSealWho( int player ) {
	return player == 0 ? "the host" : "the guest";
}

// ---------------------------------------------------------------- what the trigger's targets reach

typedef struct {
	char	names[COOP_SEAL_NAMES][MAX_QPATH];
	int		numNames;
	char	scripts[COOP_SEAL_SCRIPTS][MAX_QPATH];
	int		numScripts;
	int		camera;
	coopSealChain_t	*out;
} coopSealWalk_t;

static void G_CoopSealAddName( coopSealWalk_t *w, const char *name ) {
	if ( !name || !name[0] || w->numNames >= COOP_SEAL_NAMES ) {
		return;
	}
	for ( int i = 0; i < w->numNames; i++ ) {
		if ( !Q_stricmp( w->names[i], name ) ) {
			return;
		}
	}
	Q_strncpyz( w->names[w->numNames++], name, MAX_QPATH );
}

static void G_CoopSealAddScript( coopSealWalk_t *w, const char *name ) {
	if ( !name || !name[0] || w->numScripts >= COOP_SEAL_SCRIPTS ) {
		return;
	}
	char path[MAX_QPATH];
	if ( !Q_stricmpn( name, Q3_SCRIPT_DIR "/", strlen( Q3_SCRIPT_DIR ) + 1 ) ) {
		Q_strncpyz( path, name, sizeof( path ) );
	} else {
		Com_sprintf( path, sizeof( path ), "%s/%s", Q3_SCRIPT_DIR, name );
	}
	for ( int i = 0; i < w->numScripts; i++ ) {
		if ( !Q_stricmp( w->scripts[i], path ) ) {
			return;
		}
	}
	Q_strncpyz( w->scripts[w->numScripts++], path, MAX_QPATH );
}

static void G_CoopSealAddCand( coopSealWalk_t *w, const gentity_t *ent, coopSealHow_t how ) {
	coopSealChain_t *c = w->out;
	for ( int i = 0; i < c->numCands; i++ ) {
		if ( c->cand[i] == ent->s.number && c->how[i] == how ) {
			return;
		}
	}
	if ( c->numCands < COOP_SEAL_CANDS ) {
		c->cand[c->numCands] = (short)ent->s.number;
		c->how[c->numCands++] = (byte)how;
	}
}

static void G_CoopSealScriptName( void *ctx, int command, const char *name ) {
	coopSealWalk_t *w = (coopSealWalk_t *)ctx;
	if ( command == COOP_SEAL_IBI_USE ) {
		G_CoopSealAddName( w, name );
	} else if ( command == COOP_SEAL_IBI_RUN ) {
		G_CoopSealAddScript( w, name );
	}
}

static qboolean G_CoopSealClass( const gentity_t *ent, const char *classname ) {
	return (qboolean)( ent->classname && !Q_stricmp( ent->classname, classname ) );
}

// one entity a use reaches: what it can shut, and where its own uses go on
static void G_CoopSealVisit( coopSealWalk_t *w, gentity_t *ent ) {
	if ( G_CoopSealClass( ent, "func_usable" ) || G_CoopSealClass( ent, "func_wall" )
		|| G_CoopSealClass( ent, "func_door" ) || G_CoopSealClass( ent, "trigger_hurt" ) ) {
		G_CoopSealAddCand( w, ent, COOP_SEAL_BY_USE );
	} else if ( G_CoopSealClass( ent, "target_activate" ) && ent->target ) {
		for ( gentity_t *t = NULL; ( t = G_Find( t, FOFS( targetname ), ent->target ) ) != NULL; ) {
			if ( G_CoopSealClass( t, "trigger_hurt" ) ) {
				G_CoopSealAddCand( w, t, COOP_SEAL_BY_ACTIVATE );
			}
		}
	} else if ( G_CoopSealClass( ent, "target_relay" ) || G_CoopSealClass( ent, "target_delay" )
		|| G_CoopSealClass( ent, "target_random" ) || G_CoopSealClass( ent, "target_counter" ) ) {
		G_CoopSealAddName( w, ent->target );
	}
	if ( ent->behaviorSet[BSET_USE] ) {		// a target_scriptrunner's script, a func_usable's usescript
		G_CoopSealAddScript( w, ent->behaviorSet[BSET_USE] );
	}
}

static void G_CoopSealReadChain( gentity_t *trigger, coopSealChain_t *c ) {
	static coopSealWalk_t w;	// 4 KB of names: not on the stack
	memset( &w, 0, sizeof( w ) );
	memset( c, 0, sizeof( *c ) );
	w.out = c;
	c->computed = 1;
	c->target = trigger->target;
	c->listed = CoopSeal_Listed( level.mapname, trigger->target );
	G_CoopSealAddName( &w, trigger->target );
	if ( trigger->behaviorSet[BSET_USE] ) {
		G_CoopSealAddScript( &w, trigger->behaviorSet[BSET_USE] );
	}
	int names = 0, scripts = 0;
	while ( names < w.numNames || scripts < w.numScripts ) {
		while ( scripts < w.numScripts ) {
			char *buf = NULL;
			const int len = ICARUS_GetScript( w.scripts[scripts++], &buf );
			int camera = 0;
			if ( len > 0 && buf ) {
				CoopSeal_ScanScript( (const unsigned char *)buf, len, &camera, G_CoopSealScriptName, &w );
			}
			w.camera |= camera;
		}
		while ( names < w.numNames ) {
			const char *name = w.names[names++];
			for ( gentity_t *ent = NULL; ( ent = G_Find( ent, FOFS( targetname ), name ) ) != NULL; ) {
				G_CoopSealVisit( &w, ent );
			}
		}
	}
	c->cutscene = w.camera;
}

static coopSealChain_t *G_CoopSealChainOf( gentity_t *trigger ) {
	coopSealChain_t *c = &g_coopSealChain[trigger->s.number];
	if ( !c->computed || c->target != trigger->target ) {
		G_CoopSealReadChain( trigger, c );
	}
	return c;
}

// ---------------------------------------------------------------- what would shut the way now

// the players' contents a brush model holds once it is there (a func_usable takes its model's contents when it comes
// on; a playerclip-only field blocks players too). SetBrushModel sets the same model, bounds and index again.
static int G_CoopSealModelContents( gentity_t *ent ) {
	if ( !ent->model || ent->model[0] != '*' ) {
		return 0;
	}
	const int keep = ent->contents;
	gi.SetBrushModel( ent, ent->model );
	const int contents = ent->contents;
	ent->contents = keep;
	return contents;
}

// 1: this use turns the entity into something that shuts the way (it is not there now); its box where it will stand
static qboolean G_CoopSealComesOn( gentity_t *ent, coopSealHow_t how, vec3_t mins, vec3_t maxs, qboolean listed ) {
	vec3_t org;
	VectorCopy( ent->currentOrigin, org );
	if ( G_CoopSealClass( ent, "func_usable" ) ) {
		if ( ( ent->spawnflags & 8 ) || ( ent->s.eFlags & EF_SHADER_ANIM ) || ent->count ) {
			return qfalse;		// ALWAYS_ON only runs its script, a shader animator changes its picture, it is on now
		}
		if ( !listed && !( G_CoopSealModelContents( ent ) & ( CONTENTS_SOLID | CONTENTS_PLAYERCLIP ) ) ) {
			return qfalse;
		}
	} else if ( G_CoopSealClass( ent, "func_wall" ) ) {
		if ( ent->contents & CONTENTS_SOLID ) {
			return qfalse;		// use_wall takes it away
		}
	} else if ( G_CoopSealClass( ent, "func_door" ) ) {
		if ( !( ent->spawnflags & 8 ) || ent->moverState != MOVER_POS2 ) {
			return qfalse;		// only an open TOGGLE door closes when used (others close by themselves)
		}
		VectorCopy( ent->pos1, org );
	} else if ( G_CoopSealClass( ent, "trigger_hurt" ) ) {
		if ( how == COOP_SEAL_BY_USE ? ent->linked : !( ( ent->svFlags & SVF_INACTIVE ) && ent->linked ) ) {
			return qfalse;		// hurt_use toggles it; a target_activate only wakes an inactive one
		}
	} else {
		return qfalse;
	}
	VectorAdd( org, ent->mins, mins );
	VectorAdd( org, ent->maxs, maxs );
	return qtrue;
}

static int G_CoopSealsNow( gentity_t *trigger, const coopSealChain_t *c, const gentity_t *first, coopSeal_t *seals,
	int *sealEnt ) {
	int n = 0;
	for ( int i = 0; i < c->numCands && n < COOP_SEAL_MAX; i++ ) {
		gentity_t *ent = &g_entities[c->cand[i]];
		vec3_t mins, maxs;
		if ( !ent->inuse || !G_CoopSealComesOn( ent, (coopSealHow_t)c->how[i], mins, maxs, (qboolean)( c->listed > 0 ) ) ) {
			continue;
		}
		coopSeal_t *s = &seals[n];
		VectorCopy( mins, s->mins );
		VectorCopy( maxs, s->maxs );
		const int shaped = CoopSeal_Shape( s->mins, s->maxs, &s->axis );
		if ( c->listed != 1 && !shaped ) {
			continue;		// (listed 1: whatever its shape; listed 2: only blockers across a way, at any distance)
		}
		if ( c->listed <= 0 && !CoopSeal_Near( trigger->absmin, trigger->absmax, s->mins, s->maxs ) ) {
			continue;
		}
		s->forward = CoopSeal_Forward( s->mins, s->maxs, s->axis, first->currentOrigin, trigger->absmin, trigger->absmax );
		sealEnt[n++] = ent->s.number;
	}
	return n;
}

// ---------------------------------------------------------------- holding and firing

static qboolean G_CoopSealPartnerHere( int partner ) {
	const gentity_t *p = G_PlayerNum( partner );
	return (qboolean)( p && p->client && p->health > 0 && ( partner == 0 || G_CoopPartnerInWorld() ) );
}

static coopSealVerdict_t G_CoopSealDecide( const coopSealHold_t *h ) {
	const gentity_t *first = G_PlayerNum( h->first ), *partner = G_PlayerNum( 1 - h->first );
	coopSealInput_t in;
	memset( &in, 0, sizeof( in ) );
	in.partnerHere = G_CoopSealPartnerHere( 1 - h->first );
	in.cutscene = in_camera ? 1 : 0;
	in.override = g_coopSealOverride ? 1 : 0;
	in.heldMs = level.time - h->since;
	in.waitMs = coop_bothCrossWait && coop_bothCrossWait->value > 0 ? (int)( coop_bothCrossWait->value * 1000.0f ) : 0;
	if ( first ) {
		VectorCopy( first->currentOrigin, in.first );
	}
	if ( partner ) {
		VectorCopy( partner->currentOrigin, in.partner );
	}
	in.partnerTouched = h->partnerTouched;
	in.seals = h->seals;
	in.numSeals = h->numSeals;
	return CoopSeal_Decide( &in );
}

static void G_CoopSealDescribe( const int *sealEnt, int n, char *out, int size ) {
	out[0] = 0;
	for ( int i = 0; i < n; i++ ) {
		const gentity_t *e = &g_entities[sealEnt[i]];
		const int len = (int)strlen( out );
		Com_sprintf( out + len, size - len, "%s%s %d (%s)", i ? ", " : "", e->classname, e->s.number,
			e->targetname ? e->targetname : "-" );
	}
}

static void G_CoopSealHint( coopSealHold_t *h ) {
	if ( !CoopSeal_HintDue( level.time, h->lastHint ) ) {
		return;
	}
	if ( h->lastHint < 0 ) {
		gi.Printf( "COOP: %s gets the hint \"%s\" while the trap waits\n", G_CoopSealWho( h->first ), COOP_SEAL_TEXT );
	}
	h->lastHint = level.time;
	if ( h->first == 0 ) {
		G_CoopCenterPrint( COOP_SEAL_TEXT );
	} else {
		G_CoopSend( "sealwait" );
	}
}

// Touch_Multi (host), just before it sets the trigger off for `other`: qtrue = held, do not fire now
qboolean G_CoopSealHold( gentity_t *self, gentity_t *other ) {
	if ( g_coopMode != COOP_MODE_HOST || self->s.number == g_coopSealReleasing || !other || other->s.number > 1
		|| !G_IsPlayer( other ) || !coop_bothCross || !coop_bothCross->integer ) {
		return qfalse;
	}
	if ( !G_CoopSealClass( self, "trigger_once" ) && !G_CoopSealClass( self, "trigger_multiple" ) ) {
		return qfalse;
	}
	for ( int i = 0; i < COOP_SEAL_HOLDS; i++ ) {
		coopSealHold_t *h = &g_coopSealHolds[i];
		if ( h->active && h->trigger == self->s.number ) {
			if ( other->s.number != h->first && !h->partnerTouched ) {
				h->partnerTouched = 1;
				gi.Printf( "COOP: %s touched the held trigger %d too\n", G_CoopSealWho( other->s.number ), self->s.number );
			}
			return qtrue;	// G_CoopSealFrame decides
		}
	}
	if ( self->e_ThinkFunc == thinkF_multi_trigger_run || ( self->nextthink > level.time && !( self->spawnflags & 2048 ) )
		|| ( self->svFlags & SVF_INACTIVE ) ) {
		return qfalse;		// it would not fire now anyway (multi_trigger)
	}
	const coopSealChain_t *c = G_CoopSealChainOf( self );
	if ( c->listed < 0 || !c->numCands || ( c->cutscene && c->listed <= 0 ) ) {
		return qfalse;
	}
	coopSealHold_t h;
	memset( &h, 0, sizeof( h ) );
	h.numSeals = G_CoopSealsNow( self, c, other, h.seals, h.sealEnt );
	if ( !h.numSeals ) {
		return qfalse;
	}
	h.active = 1;
	h.trigger = self->s.number;
	h.first = other->s.number;
	h.since = level.time;
	h.lastHint = -1;
	char what[256];
	G_CoopSealDescribe( h.sealEnt, h.numSeals, what, sizeof( what ) );
	const coopSealVerdict_t v = G_CoopSealDecide( &h );
	if ( CoopSeal_Fires( v ) ) {
		gi.Printf( "COOP: %s sets off %s %d (-> %s), which shuts %s: fires, %s\n", G_CoopSealWho( h.first ),
			self->classname, self->s.number, self->target ? self->target : "-", what, CoopSeal_Words( v ) );
		return qfalse;
	}
	for ( int i = 0; i < COOP_SEAL_HOLDS; i++ ) {
		if ( !g_coopSealHolds[i].active ) {
			g_coopSealHolds[i] = h;
			gi.Printf( "COOP: %s sets off %s %d (-> %s), which would shut %s with %s on the other side: held until "
				"both are past it\n", G_CoopSealWho( h.first ), self->classname, self->s.number,
				self->target ? self->target : "-", what, G_CoopSealWho( 1 - h.first ) );
			G_CoopSealHint( &g_coopSealHolds[i] );
			return qtrue;
		}
	}
	return qfalse;			// no room to hold it: as in single player
}

// G_RunFrame (host): held traps fire once both players are past them
void G_CoopSealFrame( void ) {
	if ( g_coopMode != COOP_MODE_HOST ) {
		return;
	}
	for ( int i = 0; i < COOP_SEAL_HOLDS; i++ ) {
		coopSealHold_t *h = &g_coopSealHolds[i];
		if ( !h->active ) {
			continue;
		}
		gentity_t *trigger = &g_entities[h->trigger];
		if ( !trigger->inuse || trigger->e_TouchFunc == touchF_NULL ) {
			gi.Printf( "COOP: held trigger %d is gone\n", h->trigger );
			h->active = 0;
			continue;
		}
		gentity_t *first = G_PlayerNum( h->first );
		if ( !first || ( h->first == 1 && !G_CoopPartnerInWorld() ) ) {
			gi.Printf( "COOP: %s, who set off trigger %d, left: it waits for a new touch\n", G_CoopSealWho( h->first ),
				h->trigger );
			h->active = 0;
			continue;
		}
		const coopSealVerdict_t v = G_CoopSealDecide( h );
		if ( !CoopSeal_Fires( v ) ) {
			G_CoopSealHint( h );
			continue;
		}
		gi.Printf( "COOP: held %s %d (-> %s) fires after %d ms: %s\n", trigger->classname, h->trigger,
			trigger->target ? trigger->target : "-", level.time - h->since, CoopSeal_Words( v ) );
		h->active = 0;
		g_coopSealReleasing = h->trigger;
		multi_trigger( trigger, first );
		g_coopSealReleasing = -1;
	}
	g_coopSealOverride = qfalse;
}

// console (host): coop_crossnow - every held trap fires now
void G_CoopCrossNow_f( void ) {
	int held = 0;
	for ( int i = 0; i < COOP_SEAL_HOLDS; i++ ) {
		held += g_coopSealHolds[i].active;
	}
	gi.Printf( "COOP: coop_crossnow: %d held trap(s) fire\n", held );
	g_coopSealOverride = (qboolean)( held > 0 );
}

// guest: the host holds a trap we set off until the host is past it too
void G_CoopSealWaitCmd( void ) {
	static int lastLog = -100000;
	G_CoopCenterPrint( COOP_SEAL_TEXT );
	if ( level.time - lastLog >= 10000 || level.time < lastLog ) {
		lastLog = level.time;
		gi.Printf( "COOP: the host holds a trap we set off until the partner is past it too\n" );
	}
}
