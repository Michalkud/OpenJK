// Coop, Jedi Academy: combat and identity of the two players.
//
// Identity: each machine sends its own player's character (model, skin parts, tint, voice, saber names) as the
// game command "ident"; the other one builds its puppet from it. saberInfo_t holds pointers and handles of the
// sender's memory, so the receiver keeps its own parsed copy and takes only the live blades from the snapshots.
//
// Force: an effect is applied by the machine that owns the target. Push and pull choose their targets where the
// power is used; a target of the partner goes as "fthrow" and the owner runs ForceThrow for that one target.
// Mind trick goes as "ftele". Grip and drain run for a while: the owner of the held one runs the partner's power
// for its movement (no damage there, the user's machine does the damage and it comes as a "hit").
#include "g_local.h"
#include "b_local.h"
#include "g_functions.h"
#include "wp_saber.h"
#include "../cgame/cg_local.h"
#include "g_coop.h"

extern cvar_t	*g_char_model, *g_char_skin_head, *g_char_skin_torso, *g_char_skin_legs;
extern void		G_SetG2PlayerModel( gentity_t * const ent, const char *modelName, const char *customSkin, const char *surfOff, const char *surfOn );
extern void		G_RemovePlayerModel( gentity_t *ent );
extern void		G_RemoveWeaponModels( gentity_t *ent );
extern void		G_AddWeaponModels( gentity_t *ent );
extern void		ForceTelepathy( gentity_t *self );
extern void		ForceGrip( gentity_t *self );
extern void		ForceLightning( gentity_t *self );
extern void		ForceDrain( gentity_t *self, qboolean triedDrain2 = qfalse );
extern void		G_CoopRunForcePower( gentity_t *self, int power );		// wp_saber.cpp
extern void		WP_ForcePowerStop( gentity_t *self, forcePowers_t forcePower );

qboolean		g_coopMirroring;		// we run the partner's grip/drain here: no damage
gentity_t		*g_coopThrowTarget;		// ForceThrow for this one target, chosen by the partner
gentity_t		*g_coopTeleTarget;		// ForceTelepathy on this one, chosen by the partner

// ---------------------------------------------------------------- identity

#define COOP_IDENT_CHECK_MS		500
#define COOP_IDENT_RESEND_MS	5000

typedef struct {
	char	model[MAX_QPATH];
	char	skin[MAX_QPATH];
	int		rgb[3];
	char	snd[MAX_QPATH];
	char	saber[MAX_SABERS][MAX_QPATH];
} coopIdent_t;

static int			g_testAt;				// coop_test_cfg: 0 partner not seen yet, -1 done
static coopIdent_t	g_partnerIdent;			// from the partner, "" model: none yet
static qboolean		g_partnerIdentApplied;
static char			g_sentIdent[512];
static int			g_sentIdentTime, g_identCheckTime;
static qboolean		g_wasInWorld;
static int			g_held[MAX_CLIENTS + MAX_GENTITIES][2];	// [entity][0 grip, 1 drain]: whom we hold for the partner

void G_CoopForceInit( void ) {
	memset( &g_partnerIdent, 0, sizeof( g_partnerIdent ) );
	g_partnerIdentApplied = qfalse;
	g_sentIdent[0] = 0;
	g_sentIdentTime = g_identCheckTime = 0;
	g_wasInWorld = qfalse;
	g_testAt = 0;
	g_coopMirroring = qfalse;
	g_coopThrowTarget = g_coopTeleTarget = NULL;
	for ( int i = 0; i < MAX_GENTITIES; i++ ) {
		g_held[i][0] = g_held[i][1] = ENTITYNUM_NONE;
	}
}

static const char *G_CoopIdentArg( const char *s ) {
	return s && s[0] && !strchr( s, ' ' ) ? s : "-";
}

static void G_CoopBuildIdent( char *out, int size ) {
	const gentity_t *ent = &g_entities[0];
	char model[MAX_QPATH], skin[MAX_QPATH];
	if ( ent->NPC_type && Q_stricmp( ent->NPC_type, "player" ) ) {
		// a script or the console changed our model: "name", "name|skin" or "name|head|torso|legs"
		Q_strncpyz( model, ent->NPC_type, sizeof( model ) );
		char *p = strchr( model, '|' );
		Q_strncpyz( skin, p ? p + 1 : "", sizeof( skin ) );
		if ( p ) {
			*p = 0;
		}
	} else {
		Q_strncpyz( model, g_char_model->string, sizeof( model ) );
		if ( !Q_stricmp( level.mapname, "hoth2" ) || !Q_stricmp( level.mapname, "hoth3" ) ) {	// as G_SetSkin
			Com_sprintf( skin, sizeof( skin ), "%s|torso_g1|lower_e1", g_char_skin_head->string );
		} else {
			Com_sprintf( skin, sizeof( skin ), "%s|%s|%s", g_char_skin_head->string, g_char_skin_torso->string, g_char_skin_legs->string );
		}
	}
	if ( strstr( skin, "model_default" ) ) {
		skin[0] = 0;
	}
	const byte *rgba = ent->client->renderInfo.customRGBA;
	const char *saber[MAX_SABERS];
	for ( int i = 0; i < MAX_SABERS; i++ ) {
		const qboolean has = (qboolean)( i == 0 || ent->client->ps.dualSabers );
		saber[i] = has ? ent->client->ps.saber[i].name : NULL;
	}
	Com_sprintf( out, size, "ident %s %s %d %d %d %s %s %s", G_CoopIdentArg( model ), G_CoopIdentArg( skin ),
		rgba[0], rgba[1], rgba[2], G_CoopIdentArg( ent->client->clientInfo.customBasicSoundDir ),
		G_CoopIdentArg( saber[0] ), G_CoopIdentArg( saber[1] ) );
}

static void G_CoopSendIdent( void ) {
	const gentity_t *ent = &g_entities[0];
	const qboolean inWorld = G_CoopPartnerInWorld();
	if ( !inWorld || !ent->inuse || !ent->client || !g_char_model ) {
		g_wasInWorld = inWorld;
		return;
	}
	if ( g_wasInWorld && level.time >= g_identCheckTime && level.time < g_identCheckTime + COOP_IDENT_CHECK_MS ) {
		return;
	}
	g_identCheckTime = level.time;
	char ident[512];
	G_CoopBuildIdent( ident, sizeof( ident ) );
	const qboolean changed = (qboolean)( strcmp( ident, g_sentIdent ) != 0 );
	if ( !g_wasInWorld || changed || level.time - g_sentIdentTime > COOP_IDENT_RESEND_MS || level.time < g_sentIdentTime ) {
		if ( changed || !g_wasInWorld ) {
			gi.Printf( "COOP: sending our character: %s\n", ident );
		}
		Q_strncpyz( g_sentIdent, ident, sizeof( g_sentIdent ) );
		g_sentIdentTime = level.time;
		G_CoopSend( "%s", ident );
	}
	g_wasInWorld = qtrue;
}

static const char *G_CoopIdentIn( int arg ) {
	const char *s = gi.argv( arg );
	return strcmp( s, "-" ) && !strstr( s, ".." ) ? s : "";
}

static void G_CoopCmd_Ident( void ) {
	coopIdent_t in;
	memset( &in, 0, sizeof( in ) );
	Q_strncpyz( in.model, G_CoopIdentIn( 2 ), sizeof( in.model ) );
	Q_strncpyz( in.skin, G_CoopIdentIn( 3 ), sizeof( in.skin ) );
	for ( int i = 0; i < 3; i++ ) {
		in.rgb[i] = atoi( gi.argv( 4 + i ) ) & 255;
	}
	Q_strncpyz( in.snd, G_CoopIdentIn( 7 ), sizeof( in.snd ) );
	for ( int i = 0; i < MAX_SABERS; i++ ) {
		Q_strncpyz( in.saber[i], G_CoopIdentIn( 8 + i ), sizeof( in.saber[i] ) );
	}
	if ( memcmp( &in, &g_partnerIdent, sizeof( in ) ) ) {
		g_partnerIdent = in;
		g_partnerIdentApplied = qfalse;
	}
}

void G_CoopForcePuppetSpawned( void ) {
	g_partnerIdentApplied = qfalse;
}

static void G_CoopApplyIdent( void ) {
	gentity_t *ent = &g_entities[1];
	if ( g_partnerIdentApplied || !g_partnerIdent.model[0] || !ent->inuse || !ent->client || ent->playerModel < 0 ) {
		return;
	}
	g_partnerIdentApplied = qtrue;
	playerState_t *ps = &ent->client->ps;
	G_RemoveWeaponModels( ent );
	G_RemovePlayerModel( ent );
	G_SetG2PlayerModel( ent, g_partnerIdent.model, g_partnerIdent.skin[0] ? g_partnerIdent.skin : NULL, NULL, NULL );
	byte *rgba = ent->client->renderInfo.customRGBA;
	for ( int i = 0; i < 3; i++ ) {
		rgba[i] = (byte)g_partnerIdent.rgb[i];
	}
	rgba[3] = ( rgba[0] || rgba[1] || rgba[2] ) ? 255 : 0;
	if ( g_partnerIdent.snd[0] ) {
		ent->client->clientInfo.customBasicSoundDir = G_NewString( g_partnerIdent.snd );
	}
	for ( int i = 0; i < MAX_SABERS; i++ ) {
		if ( !g_partnerIdent.saber[i][0] ) {
			continue;
		}
		// the parse resets the blades: keep the live ones
		const saberInfo_t live = ps->saber[i];
		WP_SaberParseParms( g_partnerIdent.saber[i], &ps->saber[i] );
		for ( int b = 0; b < MAX_BLADES; b++ ) {
			ps->saber[i].blade[b] = live.blade[b];
		}
		if ( live.numBlades > 0 && live.name ) {
			ps->saber[i].numBlades = live.numBlades;
		}
	}
	if ( ps->weapon != WP_NONE ) {
		G_AddWeaponModels( ent );
	}
	// the new model starts in its bind pose
	const int legs = ps->legsAnim, torso = ps->torsoAnim, legsTimer = ps->legsAnimTimer, torsoTimer = ps->torsoAnimTimer;
	NPC_SetAnim( ent, SETANIM_LEGS, legs, SETANIM_FLAG_OVERRIDE | SETANIM_FLAG_RESTART );
	NPC_SetAnim( ent, SETANIM_TORSO, torso, SETANIM_FLAG_OVERRIDE | SETANIM_FLAG_RESTART );
	ps->legsAnimTimer = legsTimer;
	ps->torsoAnimTimer = torsoTimer;
	gi.Printf( "COOP: partner's character: model %s skin %s tint %d %d %d, saber %s (%s) %s (%s)\n", g_partnerIdent.model,
		g_partnerIdent.skin[0] ? g_partnerIdent.skin : "default", rgba[0], rgba[1], rgba[2],
		g_partnerIdent.saber[0], ps->saber[0].model ? ps->saber[0].model : "none",
		g_partnerIdent.saber[1], g_partnerIdent.saber[1][0] && ps->saber[1].model ? ps->saber[1].model : "none" );
}

// the snapshot's playerState into a replica: its saberInfo pointers are blanked and its sound, effect and
// shader handles are the sender's numbers, so ours stay and only the live blades come over
void G_CoopApplySabers( playerState_t *ps, const playerState_t *in ) {
	saberInfo_t keep[MAX_SABERS];
	for ( int i = 0; i < MAX_SABERS; i++ ) {
		keep[i] = ps->saber[i];
	}
	*ps = *in;
	for ( int i = 0; i < MAX_SABERS; i++ ) {
		const saberInfo_t *live = &in->saber[i];
		for ( int b = 0; b < MAX_BLADES; b++ ) {
			keep[i].blade[b] = live->blade[b];
		}
		keep[i].numBlades = live->numBlades;
		ps->saber[i] = keep[i];
	}
}

// ---------------------------------------------------------------- the thrown saber

// The partner's thrown saber: its saber entity is not in the snapshots, ours is placed where the owner says.
// A replica NPC's saber is replicated as an entity but has no Ghoul2 model here.
static void G_CoopSaberModel( gentity_t *saber, const gentity_t *owner ) {
	const char *model = owner->client->ps.saber[0].model;
	if ( saber->ghoul2.size() || !model || !model[0] ) {
		return;
	}
	saber->s.modelindex = G_ModelIndex( model );
	gi.G2API_InitGhoul2Model( saber->ghoul2, model, saber->s.modelindex, NULL_HANDLE, NULL_HANDLE, 0, 0 );
	if ( saber->ghoul2.size() ) {
		gi.G2API_AddBolt( &saber->ghoul2[0], "*flash" );
	}
}

// in the hand: the host needs the saber entity as the blocker of bolts and blades, as WP_SaberUpdate's full-size
// box for a player who is not attacking (the missile code then rolls the block by saber defense and facing)
static qboolean G_CoopPuppetBlocks( const gentity_t *ent ) {
	const playerState_t *ps = &ent->client->ps;
	return (qboolean)( g_coopMode == COOP_MODE_HOST && ent->health > 0 && ps->weapon == WP_SABER && ps->weaponTime <= 0
		&& ps->saber[0].blade[0].length > 0 && ps->forcePowerLevel[FP_SABER_DEFENSE] > FORCE_LEVEL_0 );
}

void G_CoopPuppetSaber( gentity_t *ent, const coopEntExtra_t *ex ) {
	gclient_t *cl = ent->client;
	const int n = cl->ps.saberEntityNum;
	gentity_t *saber = ( n > 0 && n < ENTITYNUM_WORLD && g_entities[n].inuse && g_entities[n].owner == ent ) ? &g_entities[n] : NULL;
	const qboolean flying = (qboolean)( saber && saber->linked && !( saber->svFlags & SVF_NOCLIENT ) );
	const qboolean blocks = (qboolean)( !ex->saberInFlight && G_CoopPuppetBlocks( ent ) );
	if ( !ex->saberInFlight ) {
		cl->ps.saberInFlight = qfalse;
		if ( flying ) {
			gi.Printf( "COOP: the partner's saber is back in its hand\n" );
		}
		if ( !blocks ) {
			if ( saber && saber->linked ) {
				saber->contents = 0;
				gi.unlinkentity( saber );
			}
			return;
		}
	}
	if ( !saber ) {
		saber = G_Spawn();
		saber->classname = "lightsaber";
		saber->s.eType = ET_GENERAL;
		saber->s.weapon = WP_SABER;
		saber->owner = ent;
		saber->s.otherEntityNum = ent->s.number;
		cl->ps.saberEntityNum = saber->s.number;
	}
	G_CoopSaberModel( saber, ent );
	if ( blocks ) {
		vec3_t yaw = { 0, cl->ps.viewangles[YAW], 0 }, fwd, at;
		AngleVectors( yaw, fwd, NULL, NULL );
		VectorMA( ent->currentOrigin, 12, fwd, at );
		for ( int i = 0; i < 3; i++ ) {
			saber->mins[i] = ent->mins[i] - 8;
			saber->maxs[i] = ent->maxs[i] + 8;
		}
		saber->svFlags = SVF_NOCLIENT;	// not drawn: the blade is in the hand
		saber->contents = CONTENTS_LIGHTSABER;
		saber->clipmask = MASK_SHOT | CONTENTS_LIGHTSABER;
		G_SetOrigin( saber, at );
		gi.linkentity( saber );
		return;
	}
	if ( !flying ) {
		gi.Printf( "COOP: the partner's saber flies (entity %d, model %s)\n", saber->s.number,
			cl->ps.saber[0].model ? cl->ps.saber[0].model : "none" );
	}
	VectorSet( saber->mins, -3.0f, -3.0f, -3.0f );
	VectorSet( saber->maxs, 3.0f, 3.0f, 3.0f );
	saber->contents = 0;
	saber->s.eFlags &= ~EF_NODRAW;
	saber->svFlags = SVF_USE_CURRENT_ORIGIN;
	G_SetOrigin( saber, ex->saberOrigin );
	G_SetAngles( saber, ex->saberAngles );
	gi.linkentity( saber );
}

void G_CoopReplicaSaberEnt( gentity_t *ent ) {
	if ( !ent->client && ent->classname && !Q_stricmp( ent->classname, "lightsaber" ) && ent->owner && ent->owner->client ) {
		G_CoopSaberModel( ent, ent->owner );
	}
}

void G_CoopFreePuppetSaber( gentity_t *ent ) {
	if ( !ent->client ) {
		return;
	}
	const int n = ent->client->ps.saberEntityNum;
	if ( n > 0 && n < ENTITYNUM_WORLD && g_entities[n].inuse && g_entities[n].owner == ent ) {
		G_FreeEntity( &g_entities[n] );
		ent->client->ps.saberEntityNum = 0;
	}
}

// ---------------------------------------------------------------- force powers

// The powers aim and hold from renderInfo's eye and hand points, which only cgame writes, when it draws the
// body: for the partner's entity out of our view they stay where it was last seen (or zero). Estimate them then.
static void G_CoopBodyPoints( gentity_t *ent ) {
	renderInfo_t *ri = &ent->client->renderInfo;
	vec3_t eye, fwd, right;
	VectorCopy( ent->currentOrigin, eye );
	eye[2] += ent->client->ps.viewheight;
	if ( DistanceSquared( ri->eyePoint, eye ) > 40.0f * 40.0f ) {
		VectorCopy( eye, ri->eyePoint );
	}
	if ( DistanceSquared( ri->handLPoint, ent->currentOrigin ) > 56.0f * 56.0f ) {
		AngleVectors( ent->client->ps.viewangles, fwd, right, NULL );
		VectorMA( ent->currentOrigin, 16, fwd, ri->handLPoint );
		VectorMA( ri->handLPoint, -8, right, ri->handLPoint );
		ri->handLPoint[2] += 16;
	}
}

static int G_CoopForceWire( const gentity_t *ent ) {
	const int n = ent->s.number;
	return n == 0 ? 1 : n == 1 ? 0 : n;
}

static gentity_t *G_CoopForceEnt( const char *arg ) {
	const int n = atoi( arg );
	return ( n >= 0 && n < ENTITYNUM_WORLD && g_entities[n].inuse ) ? &g_entities[n] : NULL;
}

// ForceThrow chose target; qtrue: it is the partner's, its machine does the rest
qboolean G_CoopForwardThrow( gentity_t *self, gentity_t *target, qboolean pull ) {
	if ( g_coopMode == COOP_MODE_SOLO || g_coopThrowTarget ) {
		return qfalse;
	}
	if ( self->s.number < MAX_CLIENTS && target->s.number < MAX_CLIENTS ) {
		return qtrue;	// the players do not push each other
	}
	if ( G_CoopOwnsEnt( target ) ) {
		return qfalse;
	}
	if ( G_CoopOwnsEnt( self ) ) {
		G_CoopSend( "fthrow %d %d %d", G_CoopForceWire( self ), G_CoopForceWire( target ), pull ? 1 : 0 );
	}
	return qtrue;
}

static void G_CoopCmd_Throw( void ) {
	gentity_t *self = G_CoopForceEnt( gi.argv( 2 ) );
	gentity_t *target = G_CoopForceEnt( gi.argv( 3 ) );
	if ( !self || !self->client || !target || !G_CoopOwnsEnt( target ) ) {
		return;
	}
	const qboolean pull = (qboolean)( atoi( gi.argv( 4 ) ) != 0 );
	const float was = target->client ? VectorLength( target->client->ps.velocity ) : 0;
	G_CoopBodyPoints( self );
	g_coopThrowTarget = target;
	ForceThrow( self, pull, qfalse );
	g_coopThrowTarget = NULL;
	gi.Printf( "COOP: the partner's %s on %d (%s): velocity %.0f -> %.0f, anim %d\n", pull ? "pull" : "push",
		target->s.number, target->classname, was, target->client ? VectorLength( target->client->ps.velocity ) : 0,
		target->client ? target->client->ps.legsAnim : -1 );
}

// drain takes force points before health: points of one of the partner's go to its machine
void G_CoopForwardDrain( gentity_t *self, gentity_t *target, int points ) {
	if ( points > 0 && !g_coopMirroring && !G_CoopOwnsEnt( target ) && G_CoopOwnsEnt( self ) ) {
		G_CoopSend( "fdrain %d %d", G_CoopForceWire( target ), points );
	}
}

static void G_CoopCmd_Drain( void ) {
	gentity_t *target = G_CoopForceEnt( gi.argv( 2 ) );
	const int points = atoi( gi.argv( 3 ) );
	if ( !target || !target->client || !G_CoopOwnsEnt( target ) || points <= 0 ) {
		return;
	}
	playerState_t *ps = &target->client->ps;
	const int was = ps->forcePower;
	ps->forcePower = points < was ? was - points : 0;
	ps->forcePowerRegenDebounceTime = level.time + 800;
	gi.Printf( "COOP: the partner drains %d: force %d -> %d\n", target->s.number, was, ps->forcePower );
}

qboolean G_CoopForwardMindTrick( gentity_t *self, gentity_t *target ) {
	if ( g_coopMode == COOP_MODE_SOLO || g_coopTeleTarget || !target->client || G_CoopOwnsEnt( target ) ) {
		return qfalse;
	}
	if ( G_CoopOwnsEnt( self ) ) {
		G_CoopSend( "ftele %d %d", G_CoopForceWire( self ), G_CoopForceWire( target ) );
	}
	return qtrue;
}

static void G_CoopCmd_Tele( void ) {
	gentity_t *self = G_CoopForceEnt( gi.argv( 2 ) );
	gentity_t *target = G_CoopForceEnt( gi.argv( 3 ) );
	if ( !self || !self->client || !target || !target->NPC || !G_CoopOwnsEnt( target ) ) {
		return;
	}
	G_CoopBodyPoints( self );
	g_coopTeleTarget = target;
	// level 4 takes the NPC over, and nobody here would drive it: the partner's trick stops at 3
	int &level3 = self->client->ps.forcePowerLevel[FP_TELEPATHY];
	const int had = level3;
	if ( level3 > FORCE_LEVEL_3 ) {
		level3 = FORCE_LEVEL_3;
	}
	ForceTelepathy( self );
	level3 = had;
	g_coopTeleTarget = NULL;
	gi.Printf( "COOP: the partner's mind trick on %d (%s): confused %d charmed %d enemy %d\n", target->s.number,
		target->NPC_type, target->NPC->confusionTime > level.time, target->NPC->charmedTime > level.time,
		target->enemy ? target->enemy->s.number : -1 );
}

// grip and drain of the partner's side holding one of ours: we move it, the partner does the damage
static void G_CoopHeld( gentity_t *ent, int slot, int power, int victim ) {
	int *held = &g_held[ent->s.number][slot];
	const qboolean active = (qboolean)( ( ent->client->ps.forcePowersActive & ( 1 << power ) ) && ent->health > 0
		&& victim >= 0 && victim < ENTITYNUM_WORLD && g_entities[victim].inuse && g_entities[victim].client
		&& G_CoopOwnsEnt( &g_entities[victim] ) );
	if ( *held != ENTITYNUM_NONE && ( !active || *held != victim ) ) {
		// let go: the stop releases whom forceGripEntityNum / forceDrainEntityNum names
		playerState_t *ps = &ent->client->ps;
		int *num = power == FP_GRIP ? &ps->forceGripEntityNum : &ps->forceDrainEntityNum;
		const int now = *num, powers = ps->forcePowersActive;
		if ( g_entities[*held].inuse && g_entities[*held].client ) {
			*num = *held;
			ps->forcePowersActive |= 1 << power;
			g_coopMirroring = qtrue;
			WP_ForcePowerStop( ent, (forcePowers_t)power );
			g_coopMirroring = qfalse;
		}
		*num = now;
		ps->forcePowersActive = powers;
		gi.Printf( "COOP: the partner's %s by %d lets go of %d\n", power == FP_GRIP ? "grip" : "drain", ent->s.number, *held );
		*held = ENTITYNUM_NONE;
	}
	if ( !active ) {
		return;
	}
	if ( *held == ENTITYNUM_NONE ) {
		*held = victim;
		gi.Printf( "COOP: the partner's %s by %d holds our %d (%s)\n", power == FP_GRIP ? "grip" : "drain", ent->s.number,
			victim, g_entities[victim].classname );
	}
	const playerState_t was = ent->client->ps;
	G_CoopBodyPoints( ent );
	g_coopMirroring = qtrue;
	G_CoopRunForcePower( ent, power );
	g_coopMirroring = qfalse;
	ent->client->ps.forcePowersActive = was.forcePowersActive;	// only the owner ends it
	ent->client->ps.forceGripEntityNum = was.forceGripEntityNum;
	ent->client->ps.forceDrainEntityNum = was.forceDrainEntityNum;
}

// guest: a saber entity's s.modelindex is a slot of CS_MODELS in the order this machine registered its models,
// and the sync gives the slots to the host's: look the model up by name again (as the JK2 co-op)
static void G_CoopKeepSaberModels( void ) {
	for ( int i = 0; i < MAX_CLIENTS; i++ ) {
		const gentity_t *owner = &g_entities[i];
		if ( !owner->inuse || !owner->client || !owner->client->ps.saber[0].model ) {
			continue;
		}
		const int n = owner->client->ps.saberEntityNum;
		if ( n <= 0 || n >= ENTITYNUM_WORLD || !g_entities[n].inuse || g_entities[n].owner != owner ) {
			continue;
		}
		gentity_t *saber = &g_entities[n];
		if ( saber->s.modelindex <= 0 || saber->s.modelindex >= MAX_MODELS ) {
			continue;
		}
		char slot[MAX_QPATH];
		gi.GetConfigstring( CS_MODELS + saber->s.modelindex, slot, sizeof( slot ) );
		if ( Q_stricmp( slot, owner->client->ps.saber[0].model ) ) {
			const int index = G_ModelIndex( owner->client->ps.saber[0].model );
			gi.Printf( "COOP: saber model slot %d of entity %d became \"%s\", %s is slot %d now\n", saber->s.modelindex, n, slot,
				owner->client->ps.saber[0].model, index );
			saber->s.modelindex = index;
		}
	}
}

// testing: +set coop_test_cfg <file> runs it once, 300 frames after the partner is in the world (a cfg given on the
// command line runs before the map is in, and its waits cannot know how long the load takes)
static void G_CoopTestCfg( void ) {
	if ( g_testAt < 0 || !G_CoopPartnerInWorld() ) {
		return;
	}
	// frames, not level.time: the guest's level.time jumps to the host's when its world is synced
	if ( ++g_testAt == 300 ) {
		const cvar_t *cfg = gi.cvar( "coop_test_cfg", "", 0 );
		g_testAt = -1;
		if ( cfg->string[0] ) {
			gi.SendConsoleCommand( va( "exec %s\n", cfg->string ) );
		}
	}
}

// the holder is gone (freed, or the slot is someone else's now): WP_ForcePowerStop has no holder to run on,
// so the victim is let go here, as that stop does it
static void G_CoopHeldOrphan( int holder ) {
	for ( int slot = 0; slot < 2; slot++ ) {
		const int victim = g_held[holder][slot];
		if ( victim == ENTITYNUM_NONE ) {
			continue;
		}
		g_held[holder][slot] = ENTITYNUM_NONE;
		gentity_t *v = &g_entities[victim];
		if ( victim < 0 || victim >= ENTITYNUM_WORLD || !v->inuse || !v->client ) {
			continue;
		}
		if ( slot == 0 ) {
			playerState_t *ps = &v->client->ps;
			v->s.loopSound = 0;
			ps->eFlags &= ~EF_FORCE_GRIPPED;
			if ( ps->torsoAnim == BOTH_CHOKE1 || ps->torsoAnim == BOTH_CHOKE3 ) {
				ps->torsoAnimTimer = 0;
			}
			if ( ps->legsAnim == BOTH_CHOKE1 || ps->legsAnim == BOTH_CHOKE3 ) {
				ps->legsAnimTimer = 0;
			}
		} else {
			v->client->ps.eFlags &= ~EF_FORCE_DRAINED;
		}
		gi.Printf( "COOP: the partner's %s by %d is gone, %d is free\n", slot == 0 ? "grip" : "drain", holder, victim );
	}
}

void G_CoopForceFrame( void ) {
	if ( g_coopMode == COOP_MODE_SOLO ) {
		return;
	}
	G_CoopTestCfg();
	G_CoopSendIdent();
	G_CoopApplyIdent();
	if ( g_coopMode == COOP_MODE_GUEST ) {	// only its slots move; the host's saber[0].model is junk after a load
		G_CoopKeepSaberModels();		// (a save keeps 32 bits of the pointer) until ClientSpawn reparses it
	}
	for ( int i = 1; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !PInUse( i ) || !ent->client || G_CoopOwnsEnt( ent ) ) {
			G_CoopHeldOrphan( i );
			continue;
		}
		G_CoopHeld( ent, 0, FP_GRIP, ent->client->ps.forceGripEntityNum );
		G_CoopHeld( ent, 1, FP_DRAIN, ent->client->ps.forceDrainEntityNum );
	}
}

qboolean G_CoopForceCommand( const char *name ) {
	if ( !Q_stricmp( name, "ident" ) ) {
		G_CoopCmd_Ident();
	} else if ( !Q_stricmp( name, "fthrow" ) ) {
		G_CoopCmd_Throw();
	} else if ( !Q_stricmp( name, "fdrain" ) ) {
		G_CoopCmd_Drain();
	} else if ( !Q_stricmp( name, "ftele" ) ) {
		G_CoopCmd_Tele();
	} else {
		return qfalse;
	}
	return qtrue;
}

// ---------------------------------------------------------------- console (testing)

// an entity number, or the nearest living client of that NPC type
static gentity_t *G_CoopTestEnt( const char *arg ) {
	if ( arg[0] >= '0' && arg[0] <= '9' ) {
		return G_CoopForceEnt( arg );
	}
	gentity_t *best = NULL;
	for ( int i = 1; i < globals.num_entities; i++ ) {
		gentity_t *e = &g_entities[i];
		if ( PInUse( i ) && e->client && e->health > 0 && e->NPC_type && !Q_stricmp( e->NPC_type, arg )
			&& ( !best || DistanceSquared( e->currentOrigin, g_entities[0].currentOrigin )
				< DistanceSquared( best->currentOrigin, g_entities[0].currentOrigin ) ) ) {
			best = e;
		}
	}
	return best;
}

// coop_look *<brush model> <distance>: stand where the brush entity is in front of us and look at it
static void G_CoopLookBrush( const char *model, float dist ) {
	gentity_t *me = &g_entities[0];
	for ( int i = 1; i < globals.num_entities; i++ ) {
		gentity_t *it = &g_entities[i];
		if ( !PInUse( i ) || !it->model || Q_stricmp( it->model, model ) ) {
			continue;
		}
		vec3_t mid;
		VectorAdd( it->absmin, it->absmax, mid );
		VectorScale( mid, 0.5f, mid );
		for ( int yaw = 0; yaw < 360; yaw += 15 ) {
			vec3_t a = { 0, (float)yaw, 0 }, fwd, eye;
			AngleVectors( a, fwd, NULL, NULL );
			VectorMA( mid, dist, fwd, eye );
			trace_t tr;
			gi.trace( &tr, eye, vec3_origin, vec3_origin, mid, ENTITYNUM_NONE, MASK_SHOT, (EG2_Collision)0, 0 );
			if ( tr.startsolid || tr.entityNum != i ) {
				continue;
			}
			vec3_t angles, dir;
			VectorCopy( eye, me->client->ps.origin );
			me->client->ps.origin[2] -= me->client->ps.viewheight;
			VectorCopy( me->client->ps.origin, me->currentOrigin );
			VectorClear( me->client->ps.velocity );
			gi.linkentity( me );
			VectorSubtract( mid, eye, dir );
			vectoangles( dir, angles );
			SetClientViewAngle( me, angles );
			gi.Printf( "COOP: looking at %d (%s %s) state %d flags %d from %.0f %.0f %.0f\n", i, it->classname, model, it->moverState,
				it->spawnflags, eye[0], eye[1], eye[2] );
			return;
		}
		gi.Printf( "COOP: no place to see %d (%s) from\n", i, it->classname );
		return;
	}
	gi.Printf( "COOP: no entity with model %s\n", model );
}

// coop_look <entity or NPC type> [distance]: our player stands in front of it (if a distance is given) and looks at it
void G_CoopLook_f( void ) {
	gentity_t *me = &g_entities[0];
	if ( gi.argc() == 3 && gi.argv( 1 )[0] == '*' && me->client ) {
		G_CoopLookBrush( gi.argv( 1 ), (float)atof( gi.argv( 2 ) ) );
		return;
	}
	gentity_t *it = G_CoopTestEnt( gi.argv( 1 ) );
	if ( gi.argc() < 2 || !it || !me->client ) {
		gi.Printf( "usage: coop_look <entity> [distance]\n" );
		return;
	}
	vec3_t dir, angles, at;
	if ( gi.argc() > 2 ) {
		const float dist = (float)atof( gi.argv( 2 ) );
		// the first free side of it
		for ( int yaw = 0; yaw < 360; yaw += 45 ) {
			vec3_t a = { 0, (float)yaw, 0 }, fwd, spot;
			AngleVectors( a, fwd, NULL, NULL );
			VectorMA( it->currentOrigin, dist, fwd, spot );
			spot[2] += 2;
			trace_t tr;
			gi.trace( &tr, it->currentOrigin, me->mins, me->maxs, spot, it->s.number, MASK_PLAYERSOLID, (EG2_Collision)0, 0 );
			if ( tr.fraction == 1.0f && !tr.startsolid ) {
				VectorCopy( spot, me->client->ps.origin );
				VectorCopy( spot, me->currentOrigin );
				VectorClear( me->client->ps.velocity );
				gi.linkentity( me );
				break;
			}
		}
	}
	VectorCopy( me->currentOrigin, at );
	at[2] += me->client->ps.viewheight;
	VectorSubtract( it->currentOrigin, at, dir );
	if ( it->client ) {
		dir[2] += 16;
	}
	vectoangles( dir, angles );
	SetClientViewAngle( me, angles );
	gi.Printf( "COOP: looking at %d (%s) from %.0f %.0f %.0f, %.0f away\n", it->s.number, it->classname,
		me->currentOrigin[0], me->currentOrigin[1], me->currentOrigin[2], Distance( me->currentOrigin, it->currentOrigin ) );
}

// coop_force <push|pull|grip|lightning|drain|trick|all>: our player uses the power ("all": learn everything)
void G_CoopForce_f( void ) {
	gentity_t *me = &g_entities[0];
	const char *what = gi.argv( 1 );
	if ( !me->client ) {
		return;
	}
	playerState_t *ps = &me->client->ps;
	if ( !Q_stricmp( what, "all" ) ) {
		for ( int i = 0; i < NUM_FORCE_POWERS; i++ ) {
			ps->forcePowersKnown |= 1 << i;
			ps->forcePowerLevel[i] = i == FP_TELEPATHY ? FORCE_LEVEL_2 : FORCE_LEVEL_3;
		}
		ps->forcePowerMax = ps->forcePower = 200;
		gi.Printf( "COOP: our player knows all force powers\n" );
		return;
	}
	ps->forcePower = ps->forcePowerMax;
	gi.Printf( "COOP: our player uses %s\n", what );
	if ( !Q_stricmp( what, "push" ) ) {
		ForceThrow( me, qfalse, qfalse );
	} else if ( !Q_stricmp( what, "pull" ) ) {
		ForceThrow( me, qtrue, qfalse );
	} else if ( !Q_stricmp( what, "trick" ) ) {
		ForceTelepathy( me );
	} else if ( !Q_stricmp( what, "grip" ) ) {
		ForceGrip( me );
	} else if ( !Q_stricmp( what, "lightning" ) ) {
		ForceLightning( me );
	} else if ( !Q_stricmp( what, "drain" ) ) {
		ForceDrain( me, qfalse );
	}
}

// coop_who <entity>: what it is doing here
void G_CoopWho_f( void ) {
	const gentity_t *e = G_CoopTestEnt( gi.argv( 1 ) );
	if ( !e || !e->client ) {
		gi.Printf( "usage: coop_who <entity with a client>\n" );
		return;
	}
	const playerState_t *ps = &e->client->ps;
	gi.Printf( "COOP: who %d %s owner %d health %d weapon %d saber %s/%d blade %.0f colour %d flying %d enemy %d anim %d/%d at %.0f %.0f %.0f vel %.0f\n",
		e->s.number, e->NPC_type ? e->NPC_type : "", G_CoopOwner( e ), e->health, ps->weapon,
		ps->saber[0].name ? ps->saber[0].name : "-", ps->dualSabers, ps->saber[0].blade[0].length, ps->saber[0].blade[0].color,
		ps->saberInFlight, e->enemy ? e->enemy->s.number : -1, ps->legsAnim, ps->torsoAnim,
		e->currentOrigin[0], e->currentOrigin[1], e->currentOrigin[2], VectorLength( ps->velocity ) );
	gi.Printf( "COOP: who %d force %d powers 0x%x grip %d drain %d absorb %d hand %.0f %.0f %.0f\n", e->s.number, ps->forcePower,
		ps->forcePowersActive, ps->forceGripEntityNum, ps->forceDrainEntityNum, ps->forcePowerLevel[FP_ABSORB],
		e->client->renderInfo.handLPoint[0], e->client->renderInfo.handLPoint[1], e->client->renderInfo.handLPoint[2] );
}

// coop_npcforce <entity or NPC type> <push|pull|grip|drain|lightning> <0|1>: that NPC of ours uses the power
// on our player (0) or on the partner (1), to test force powers against either
void G_CoopNpcForce_f( void ) {
	gentity_t *npc = G_CoopTestEnt( gi.argv( 1 ) );
	const char *what = gi.argv( 2 );
	gentity_t *target = &g_entities[atoi( gi.argv( 3 ) ) ? 1 : 0];
	if ( gi.argc() != 4 || !npc || !npc->NPC || !npc->client || !target->inuse ) {
		gi.Printf( "usage: coop_npcforce <npc> <push|pull|grip|drain|lightning> <0|1>\n" );
		return;
	}
	playerState_t *ps = &npc->client->ps;
	for ( int i = 0; i < NUM_FORCE_POWERS; i++ ) {
		ps->forcePowersKnown |= 1 << i;
		ps->forcePowerLevel[i] = FORCE_LEVEL_3;
		ps->forcePowerDebounce[i] = 0;
	}
	ps->forcePowerMax = ps->forcePower = 200;
	ps->weaponTime = 0;
	vec3_t dir, angles;
	VectorSubtract( target->currentOrigin, npc->currentOrigin, dir );
	vectoangles( dir, angles );
	SetClientViewAngle( npc, angles );
	G_SetEnemy( npc, target );
	gi.Printf( "COOP: npc %d uses %s on %d\n", npc->s.number, what, target->s.number );
	if ( !Q_stricmp( what, "push" ) ) {
		ForceThrow( npc, qfalse, qfalse );
	} else if ( !Q_stricmp( what, "pull" ) ) {
		ForceThrow( npc, qtrue, qfalse );
	} else if ( !Q_stricmp( what, "grip" ) ) {
		ForceGrip( npc );
		if ( ps->forcePowersActive & ( 1 << FP_GRIP ) ) {
			ps->forcePowerDuration[FP_GRIP] = level.time + 2000;
		}
	} else if ( !Q_stricmp( what, "drain" ) ) {
		ForceDrain( npc, qfalse );
	} else if ( !Q_stricmp( what, "lightning" ) ) {
		ForceLightning( npc );
	}
}
