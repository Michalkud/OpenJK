// Coop, Jedi Academy: small gaps found after the port.
#include "g_local.h"
#include "g_functions.h"
#include "wp_saber.h"
#include "g_coop.h"

extern cvar_t	*g_saber, *g_saber2, *g_saber_color, *g_saber2_color;
extern void		G_SetSabersFromCVars( gentity_t *ent );
extern void		G_RemoveWeaponModels( gentity_t *ent );
extern void		G_AddWeaponModels( gentity_t *ent );
extern void		G_ReflectMissile( gentity_t *ent, gentity_t *missile, vec3_t forward );
extern void		G_MissileReflectEffect( gentity_t *ent, vec3_t org, vec3_t dir );
extern qboolean	InFront( vec3_t spot, vec3_t from, vec3_t fromAngles, float threshHold = 0.0f );
extern cvar_t	*g_spskill;

// The saber menu only sets cvars; the host's scripts apply them to the host's player, and the guest runs no
// scripts. So the guest puts its choice on its own player when the cvars change (the change may come just
// before a level change, the last applied choice is kept in a cvar).
void G_CoopSaberChoiceFrame( void ) {
	gentity_t *self = &g_entities[0];
	if ( g_coopMode != COOP_MODE_GUEST || !self->inuse || !self->client || self->health <= 0
		|| !G_CoopPartnerInWorld() || self->client->ps.saberInFlight
		|| !( self->client->ps.stats[STAT_WEAPONS] & ( 1 << WP_SABER ) ) ) {
		return;
	}
	char choice[MAX_STRING_CHARS], applied[MAX_STRING_CHARS];
	Com_sprintf( choice, sizeof( choice ), "%s,%s,%s,%s", g_saber->string, g_saber2->string,
		g_saber_color->string, g_saber2_color->string );
	gi.Cvar_VariableStringBuffer( "coop_saberApplied", applied, sizeof( applied ) );
	if ( !strcmp( choice, applied ) ) {
		return;
	}
	gi.cvar_set( "coop_saberApplied", choice );
	if ( !applied[0] ) {
		return;		// what we came with
	}
	G_RemoveWeaponModels( self );
	G_SetSabersFromCVars( self );
	if ( self->client->ps.weapon != WP_NONE ) {
		G_AddWeaponModels( self );
	}
	gi.Printf( "COOP: our saber choice applied: %s -> %s\n", choice,
		self->client->ps.saber[0].name ? self->client->ps.saber[0].name : "-" );
}

// A saber lock drives both bodies from one machine: none with a body the partner runs, or it sticks
qboolean G_CoopNoSaberLock( const gentity_t *a, const gentity_t *b ) {
	return (qboolean)( !G_CoopOwnsEnt( a ) || !G_CoopOwnsEnt( b ) );
}

// Driving another body (mind control, droids): the guest cannot drive one the host runs, it would be stuck in it
qboolean G_CoopNoViewEntity( const gentity_t *self, const gentity_t *view ) {
	return (qboolean)( g_coopMode == COOP_MODE_GUEST && self->s.number == 0 && view->client && !G_CoopOwnsEnt( view ) );
}

// A Jedi's parry of bolts is the saber entity's box around it, set by WP_SaberUpdate on the machine that runs the
// NPC: the guest's replica has none, so its shots went straight into the body. Roll the parry here, with the
// chances of G_MissileImpact's lightsaber branch (and of the box: not while the NPC is attacking).
qboolean G_CoopReplicaDeflects( gentity_t *missile, gentity_t *npc, trace_t *trace ) {
	if ( g_coopMode != COOP_MODE_GUEST || !npc->client || npc->s.number < MAX_CLIENTS || G_CoopOwnsEnt( npc )
		|| !missile->owner || !G_CoopOwnsEnt( missile->owner ) || npc->health <= 0 ) {
		return qfalse;
	}
	const playerState_t *ps = &npc->client->ps;
	if ( ps->weapon != WP_SABER || ps->saberInFlight || ps->weaponTime > 0 || ps->saber[0].blade[0].length <= 0 ) {
		return qfalse;
	}
	const int weapon = missile->s.weapon;
	if ( ( missile->splashDamage && missile->splashRadius ) || weapon == WP_NOGHRI_STICK
		|| ( g_spskill->integer > 0 && ( weapon == WP_FLECHETTE || weapon == WP_DEMP2 ) )
		|| ( g_spskill->integer > 1 && ( weapon == WP_BOWCASTER || weapon == WP_REPEATER ) )
		|| !InFront( missile->currentOrigin, npc->currentOrigin, npc->client->ps.viewangles, SABER_REFLECT_MISSILE_CONE ) ) {
		return qfalse;
	}
	static const int chance[] = { 0, 1, 3, 10 };
	const int level = ps->forcePowerLevel[FP_SABER_DEFENSE];
	if ( level <= FORCE_LEVEL_0 || !Q_irand( 0, chance[level > FORCE_LEVEL_3 ? FORCE_LEVEL_3 : level] ) ) {
		return qfalse;
	}
	vec3_t dir;
	VectorSubtract( missile->currentOrigin, npc->currentOrigin, dir );
	VectorNormalize( dir );
	G_ReflectMissile( npc, missile, dir );
	VectorCopy( missile->s.pos.trDelta, dir );
	VectorNormalize( dir );
	G_MissileReflectEffect( missile, trace->endpos, trace->plane.normal );
	gi.Printf( "COOP: %s %d deflects our shot\n", npc->NPC_type, npc->s.number );
	return qtrue;
}
