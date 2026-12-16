// Coop smoke-test hooks (tools/ja/smoke.py). Everything here is off unless the cvar coop_test_dir names a
// directory (the runner sends console commands on the game's standard input): then the game
//   - appends what happened to <dir>/events.log (one line each, flushed),
//   - keeps timescale at coop_test_speed (the game puts it back to 1 after cutscenes),
// and the console command coop_test does single test actions:
//   coop_test touch <sel> [holdms]  our player stands in the entity's box (no kill box), facing it, for holdms
//                                  real ms (default 400); presses use / attack if the trigger wants them.
//                                  The guest's touches reach the host through its puppet, as in play.
//   coop_test key <sel> [partner]   host: our player (or the guest's puppet) takes the key off the dead body
//   coop_test use <sel>             our player uses every match (the guest's use of a host entity goes to the host)
//   coop_test kill <sel>            our player hits every match for a third of its health (the guest's hit goes
//                                  to the host); the runner repeats it while the target lives
//   coop_test god                   god mode for our player
//   coop_test dump                  the live entities (not shots and effects) to <dir>/ents.json
//   coop_test fire <targetname>     host only: fires the targets directly (a plumbing baseline, not a pass)
//   coop_test var <name>            prints an ICARUS float variable (debugging a route)
// <sel>: #<entity number>, *<brush model>, @<classname>@x,y,z (unnamed, within 64 units), %<npc_type> (every NPC of
// that type) or a name (targetname, script_targetname or NPC_targetname).
#include "g_local.h"
#include "g_functions.h"
#include "g_coop.h"
#include "Q3_Interface.h"
#include <stdio.h>

extern void	SetClientViewAngle( gentity_t *ent, vec3_t angle );
extern void	G_UseTargets2( gentity_t *ent, gentity_t *activator, const char *string );

static cvar_t	*coop_test_dir, *coop_test_speed;

static struct {
	int		nextSpeedTime;
	char	readyMap[MAX_QPATH];
	int		readyFrame;
	int		partner;			// last partner-in-world seen, -1 unknown
	qboolean	holding;
	int		holdUntil;			// real ms
	vec3_t	holdPos, holdAngles;
	qboolean	pressUse, pressAttack;
	int		holdEnt;
} ct = { 0, "", -1, -1 };

static qboolean CT_On( void ) {
	if ( !coop_test_dir ) {
		coop_test_dir = gi.cvar( "coop_test_dir", "", 0 );
		coop_test_speed = gi.cvar( "coop_test_speed", "0", 0 );
	}
	return (qboolean)( coop_test_dir->string[0] != 0 );
}

static const char *CT_Role( void ) {
	return g_coopMode == COOP_MODE_HOST ? "host" : g_coopMode == COOP_MODE_GUEST ? "guest" : "solo";
}

static void CT_Event( const char *fmt, ... ) {
	va_list	argptr;
	char	text[1024];
	va_start( argptr, fmt );
	Q_vsnprintf( text, sizeof( text ), fmt, argptr );
	va_end( argptr );
	gi.Printf( "COOPTEST: %s\n", text );
	if ( !CT_On() ) {
		return;
	}
	FILE *f = fopen( va( "%s/events.log", coop_test_dir->string ), "ab" );
	if ( f ) {
		fprintf( f, "%d %d %s %s\n", gi.Milliseconds(), level.time, level.mapname, text );
		fclose( f );
	}
}

// on a swoop the player is where the vehicle is: a teleport takes the vehicle along
static void CT_Place( gentity_t *player ) {
	gentity_t *ride = player->s.m_iVehicleNum ? &g_entities[player->s.m_iVehicleNum] : NULL;
	if ( ride && ride->inuse && ride->client && ride->m_pVehicle ) {
		VectorCopy( ct.holdPos, ride->client->ps.origin );
		VectorCopy( ct.holdPos, ride->currentOrigin );
		VectorClear( ride->client->ps.velocity );
		gi.linkentity( ride );
	}
	VectorCopy( ct.holdPos, player->client->ps.origin );
	VectorCopy( ct.holdPos, player->currentOrigin );
	VectorClear( player->client->ps.velocity );
	gi.linkentity( player );
}

static void CT_Hold( void ) {
	gentity_t *player = &g_entities[0];
	if ( !player->client ) {
		ct.holding = qfalse;
		return;
	}
	if ( gi.Milliseconds() >= ct.holdUntil ) {
		ct.holding = qfalse;
		if ( ct.pressUse ) {
			gi.SendConsoleCommand( "-use\n" );
		}
		if ( ct.pressAttack ) {
			gi.SendConsoleCommand( "-attack\n" );
		}
		ct.pressUse = ct.pressAttack = qfalse;
		CT_Event( "touched %d", ct.holdEnt );
		return;
	}
	CT_Place( player );
}

// G_RunFrame, first thing
void G_CoopTestFrame( void ) {
	if ( !CT_On() ) {
		return;
	}
	const int now = gi.Milliseconds();
	if ( Q_stricmp( ct.readyMap, level.mapname ) || level.framenum < ct.readyFrame ) {
		Q_strncpyz( ct.readyMap, level.mapname, sizeof( ct.readyMap ) );
		ct.partner = -1;
		ct.holding = qfalse;
		CT_Event( "ready %s role %s", level.mapname, CT_Role() );
		if ( coop_test_speed->value > 0 ) {
			gi.cvar_set( "r_norefresh", "1" );	// a cheat cvar: set from here, devmap resets it on the command line
		}
	}
	ct.readyFrame = level.framenum;
	const int partner = G_CoopPartnerInWorld() ? 1 : 0;
	if ( partner != ct.partner ) {
		ct.partner = partner;
		CT_Event( "partner %d", partner );
	}
	if ( coop_test_speed->value > 0 && now >= ct.nextSpeedTime ) {
		ct.nextSpeedTime = now + 250;
		const cvar_t *ts = gi.cvar( "timescale", "1", 0 );
		const cvar_t *skip = gi.cvar( "skippingCinematic", "0", 0 );
		if ( !skip->integer && ts->value != coop_test_speed->value ) {
			gi.cvar_set( "timescale", coop_test_speed->string );
		}
	}
	if ( ct.holding ) {
		CT_Hold();
	}
}

// target_level_change_use, first thing (tools/ja/smoke.py looks for this line)
void G_CoopTestExit( gentity_t *self, gentity_t *activator ) {
	extern int killPlayerTimer;
	if ( !CT_On() ) {
		return;
	}
	const gentity_t *player = &g_entities[0];
	CT_Event( "exit %s activator %d dead %d killtimer %d", self->message ? self->message : "", activator ? activator->s.number : -1,
		player->client && player->client->ps.pm_type == PM_DEAD ? 1 : 0, killPlayerTimer ? 1 : 0 );
}

// ---------------------------------------------------------------- console

static qboolean CT_Matches( const gentity_t *ent, const char *sel ) {
	if ( sel[0] == '#' ) {
		return (qboolean)( ent->s.number == atoi( sel + 1 ) );
	}
	if ( sel[0] == '*' ) {
		return (qboolean)( ent->model && !Q_stricmp( ent->model, sel ) );
	}
	if ( sel[0] == '%' ) {	// %npc_type: every NPC of that type (spawned from an unnamed spawner)
		return (qboolean)( ent->client && ent->NPC && ent->NPC_type && !Q_stricmp( ent->NPC_type, sel + 1 ) );
	}
	if ( sel[0] == '@' ) {	// @classname@x,y,z: an unnamed entity of that class within 64 units of the point
		char cls[MAX_QPATH];
		Q_strncpyz( cls, sel + 1, sizeof( cls ) );
		char *at = strchr( cls, '@' );
		vec3_t point;
		if ( !at || sscanf( at + 1, "%f,%f,%f", &point[0], &point[1], &point[2] ) != 3 ) {
			return qfalse;
		}
		*at = 0;
		return (qboolean)( ent->classname && !Q_stricmp( ent->classname, cls ) && Distance( ent->currentOrigin, point ) < 64 );
	}
	return (qboolean)( ( ent->targetname && !Q_stricmp( ent->targetname, sel ) )
		|| ( ent->script_targetname && !Q_stricmp( ent->script_targetname, sel ) )
		|| ( ent->NPC_targetname && !Q_stricmp( ent->NPC_targetname, sel ) && ent->client ) );
}

static int CT_Find( const char *sel, gentity_t **out, int max ) {
	int n = 0;
	for ( int i = 2; i < globals.num_entities && n < max; i++ ) {	// 0, 1: the players
		gentity_t *ent = &g_entities[i];
		if ( PInUse( i ) && CT_Matches( ent, sel ) ) {
			out[n++] = ent;
		}
	}
	return n;
}

// a dead NPC's key is taken by walking into the body: call its touch, with our player or the partner's puppet
static void CT_Key( const char *sel, qboolean partner ) {
	gentity_t *list[8];
	const int n = CT_Find( sel, list, 8 );
	gentity_t *who = &g_entities[partner ? 1 : 0];
	for ( int i = 0; i < n; i++ ) {
		if ( list[i]->client && list[i]->health <= 0 && list[i]->message && who->client ) {
			trace_t trace;
			memset( &trace, 0, sizeof( trace ) );
			CT_Event( "key %s ent %d by %d", list[i]->message, list[i]->s.number, who->s.number );
			GEntity_TouchFunc( list[i], who, &trace );
			return;
		}
	}
	CT_Event( "nomatch key %s", sel );
}

static void CT_Touch( const char *sel, int holdms ) {
	gentity_t *list[8];
	gentity_t *player = &g_entities[0];
	const int n = CT_Find( sel, list, 8 );
	if ( !n || !player->client ) {
		CT_Event( "nomatch touch %s", sel );
		return;
	}
	gentity_t *ent = list[0];
	vec3_t pos, angles;
	VectorAdd( ent->absmin, ent->absmax, pos );
	VectorScale( pos, 0.5f, pos );
	if ( ent->absmax[2] - ent->absmin[2] > 64 ) {
		pos[2] = ent->absmin[2] + 25;	// feet near the floor of a tall trigger
	}
	VectorClear( angles );
	if ( VectorLengthSquared( ent->movedir ) > 0.1f ) {
		vectoangles( ent->movedir, angles );	// FACING triggers want this
	}
	VectorCopy( pos, ct.holdPos );
	VectorCopy( angles, ct.holdAngles );
	const int ride = player->s.m_iVehicleNum;	// read now: PlayerStateToEntityState below may clear it
	gi.unlinkentity( player );
	CT_Place( player );
	player->client->ps.eFlags ^= EF_TELEPORT_BIT;
	SetClientViewAngle( player, angles );
	PlayerStateToEntityState( &player->client->ps, &player->s );
	gi.linkentity( player );
	const qboolean isTrigger = (qboolean)( ent->classname && !Q_stricmpn( ent->classname, "trigger_", 8 ) );
	ct.pressUse = (qboolean)( isTrigger && ( ent->spawnflags & 4 ) );
	ct.pressAttack = (qboolean)( isTrigger && ( ent->spawnflags & 8 ) );
	if ( ct.pressUse ) {
		gi.SendConsoleCommand( "+use\n" );
	}
	if ( ct.pressAttack ) {
		gi.SendConsoleCommand( "+attack\n" );
	}
	ct.holding = qtrue;
	ct.holdUntil = gi.Milliseconds() + ( holdms > 0 ? holdms : 400 );
	ct.holdEnt = ent->s.number;
	CT_Event( "touch %s ent %d %s inactive %d at %.0f %.0f %.0f veh %d", sel, ent->s.number, ent->classname,
		( ent->svFlags & SVF_INACTIVE ) ? 1 : 0, pos[0], pos[1], pos[2], ride );
}

// stand beside an entity (a droid to be followed, an NPC that only walks near the player)
static void CT_Goto( const char *sel ) {
	gentity_t *list[8];
	gentity_t *player = &g_entities[0];
	if ( !CT_Find( sel, list, 8 ) || !player->client ) {
		CT_Event( "nomatch goto %s", sel );
		return;
	}
	vec3_t pos;
	VectorCopy( list[0]->currentOrigin, pos );
	pos[0] -= 64;
	pos[2] += 8;
	gi.unlinkentity( player );
	VectorCopy( pos, player->client->ps.origin );
	VectorCopy( pos, player->currentOrigin );
	VectorClear( player->client->ps.velocity );
	player->client->ps.eFlags ^= EF_TELEPORT_BIT;
	PlayerStateToEntityState( &player->client->ps, &player->s );
	gi.linkentity( player );
	CT_Event( "goto %s ent %d at %.0f %.0f %.0f", sel, list[0]->s.number, pos[0], pos[1], pos[2] );
}

static void CT_Use( const char *sel ) {
	gentity_t *list[16];
	const int n = CT_Find( sel, list, 16 );
	if ( !n ) {
		CT_Event( "nomatch use %s", sel );
		return;
	}
	for ( int i = 0; i < n; i++ ) {
		CT_Event( "use %s ent %d %s", sel, list[i]->s.number, list[i]->classname );
		GEntity_UseFunc( list[i], &g_entities[0], &g_entities[0] );
	}
}

static void CT_Kill( const char *sel ) {
	gentity_t *list[32];
	const int n = CT_Find( sel, list, 32 );
	if ( !n ) {
		CT_Event( "nomatch kill %s", sel );
		return;
	}
	for ( int i = 0; i < n; i++ ) {
		gentity_t *ent = list[i];
		if ( !ent->takedamage && !ent->client ) {
			CT_Event( "nodamage %s ent %d %s", sel, ent->s.number, ent->classname );
			continue;
		}
		if ( ent->client && ent->health <= 0 ) {
			continue;	// a second death would run its deathscript again
		}
		const int before = ent->health;
		// one hit of a third of its health (a script reacts to pain and to death; undying bosses stay at 1):
		// the runner hits again while it lives. A saber for saber-only things, a heavy weapon class for the rest.
		const int maxHealth = ent->max_health > 0 ? ent->max_health : ent->health;
		// FL_SHIELDED means saber-only for things; an assassin droid's bubble shield stops the saber instead
		const int mod = ( ( ent->flags & FL_DMG_BY_SABER_ONLY ) || ( ( ent->flags & FL_SHIELDED ) && !ent->client ) )
			? MOD_SABER : ent->client && ent->NPC_type && !Q_stricmpn( ent->NPC_type, "assassin", 8 ) ? MOD_DEMP2 : MOD_UNKNOWN;
		G_Damage( ent, &g_entities[0], &g_entities[0], NULL, NULL, maxHealth / 3 + 1,
			DAMAGE_NO_KNOCKBACK | DAMAGE_HEAVY_WEAP_CLASS, mod, HL_NONE );
		CT_Event( "kill %s ent %d %s health %d -> %d%s", sel, ent->s.number, ent->classname, before, ent->health,
			ent->NPC_targetname && !ent->client ? va( " (only %s may break it)", ent->NPC_targetname ) : "" );
	}
}

static void CT_Str( FILE *f, const char *key, const char *s ) {
	if ( !s || !s[0] ) {
		return;
	}
	fprintf( f, ",\"%s\":\"", key );
	for ( ; *s; s++ ) {
		if ( *s == '"' || *s == '\\' ) {
			fputc( '\\', f );
		}
		if ( (unsigned char)*s >= 32 ) {
			fputc( *s, f );
		}
	}
	fputc( '"', f );
}

static void CT_Dump( void ) {
	if ( !CT_On() ) {
		return;
	}
	const char *path = va( "%s/ents.json", coop_test_dir->string );
	char tmp[MAX_OSPATH];
	Q_strncpyz( tmp, va( "%s.tmp", path ), sizeof( tmp ) );
	FILE *f = fopen( tmp, "wb" );
	if ( !f ) {
		return;
	}
	const gentity_t *player = &g_entities[0];
	extern bool in_camera;
	fprintf( f, "{\"map\":\"%s\",\"time\":%d,\"role\":\"%s\",\"partner\":%d,\"player\":[%.0f,%.0f,%.0f],\"health\":%d,\"cam\":%d}\n",
		level.mapname, level.time, CT_Role(), G_CoopPartnerInWorld() ? 1 : 0,
		player->currentOrigin[0], player->currentOrigin[1], player->currentOrigin[2], player->health, in_camera ? 1 : 0 );
	for ( int i = 1; i < globals.num_entities; i++ ) {
		const gentity_t *ent = &g_entities[i];
		if ( !PInUse( i ) ) {
			continue;
		}
		if ( ent->s.eType == ET_MISSILE || ent->s.eType > ET_EVENTS || ent->freeAfterEvent ) {
			continue;	// shots and effects
		}
		fprintf( f, "{\"n\":%d", i );
		CT_Str( f, "cls", ent->classname );
		CT_Str( f, "tn", ent->targetname );
		CT_Str( f, "stn", ent->script_targetname );
		CT_Str( f, "ntn", ent->client ? ent->NPC_targetname : NULL );
		CT_Str( f, "model", ent->model && ent->model[0] == '*' ? ent->model : NULL );
		CT_Str( f, "npc", ent->client ? ent->NPC_type : NULL );
		fprintf( f, ",\"o\":[%.0f,%.0f,%.0f]", ent->currentOrigin[0], ent->currentOrigin[1], ent->currentOrigin[2] );
		fprintf( f, ",\"undying\":%d", ( ent->flags & FL_UNDYING ) ? 1 : 0 );
		fprintf( f, ",\"trig\":%d", ( ent->contents & CONTENTS_TRIGGER ) && ent->e_TouchFunc != touchF_NULL ? 1 : 0 );
		fprintf( f, ",\"spf\":%d,\"inactive\":%d,\"hp\":%d,\"dmg\":%d,\"own\":%d,\"c\":[%.0f,%.0f,%.0f]}\n", ent->spawnflags,
			( ent->svFlags & SVF_INACTIVE ) ? 1 : 0, ent->health, ent->takedamage ? 1 : 0, G_CoopOwner( ent ),
			( ent->absmin[0] + ent->absmax[0] ) * 0.5f, ( ent->absmin[1] + ent->absmax[1] ) * 0.5f, ( ent->absmin[2] + ent->absmax[2] ) * 0.5f );
	}
	fclose( f );
	rename( tmp, path );
}

void G_CoopTest_f( void ) {
	if ( !CT_On() ) {
		gi.Printf( "coop_test: only for tools/ja/smoke.py (set coop_test_dir first)\n" );
		return;
	}
	const char *what = gi.argv( 1 );
	const char *sel = gi.argv( 2 );
	if ( !Q_stricmp( what, "touch" ) && sel[0] ) {
		CT_Touch( sel, atoi( gi.argv( 3 ) ) );
	} else if ( !Q_stricmp( what, "goto" ) && sel[0] ) {
		CT_Goto( sel );
	} else if ( !Q_stricmp( what, "key" ) && sel[0] ) {
		CT_Key( sel, (qboolean)( !Q_stricmp( gi.argv( 3 ), "partner" ) ) );
	} else if ( !Q_stricmp( what, "use" ) && sel[0] ) {
		CT_Use( sel );
	} else if ( !Q_stricmp( what, "kill" ) && sel[0] ) {
		CT_Kill( sel );
	} else if ( !Q_stricmp( what, "god" ) ) {
		g_entities[0].flags |= FL_GODMODE;
		CT_Event( "god" );
	} else if ( !Q_stricmp( what, "dump" ) ) {
		CT_Dump();
		CT_Event( "dumped" );
	} else if ( !Q_stricmp( what, "fire" ) && sel[0] ) {
		if ( g_coopMode == COOP_MODE_GUEST ) {
			CT_Event( "refused fire %s (the guest's world copy would fire it alone)", sel );
			return;
		}
		CT_Event( "fire %s", sel );
		G_UseTargets2( &g_entities[0], &g_entities[0], sel );
	} else if ( !Q_stricmp( what, "var" ) && sel[0] ) {
		float value = 0;
		const int found = Quake3Game()->GetFloat( 0, sel, &value );
		CT_Event( "var %s %g%s", sel, value, found ? "" : " (not declared)" );
	} else if ( !Q_stricmp( what, "mark" ) ) {
		CT_Event( "mark %s", sel );		// the runner's sync point: everything sent before it has run
	} else {
		gi.Printf( "usage: coop_test touch <sel> [holdms] | use <sel> | kill <sel> | god | dump | fire <targetname> | mark <word>\n" );
	}
}
