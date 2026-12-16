#include "coop_local.h"
#include "coop_snap.h"
#include "coop_entnum.h"
#include "coop_cutbuf.h"

// Snapshots of the entities each machine owns (design 2, 4): host -> guest the world and the host's
// player, guest -> host the guest's player and whatever else the guest owns (missiles, M6 NPCs).
//   coop_snapshot  long mapGen, short esSize, short psSize, short exSize, long viewOrigin[3] (float bits),
//                  long blobLength, blob (coop_snap.h)
//   coop_snapack   long mapGen, long frameNum            (-1: the next one must not be a delta)
// The sender swaps entity numbers 0 <-> 1 in every field, so the receiver uses them as they come.
// Each direction has its own ring: tx (frames we sent) and rx (frames we received).

#ifdef COOP_GAME

#ifndef EF_PERMANENT
#define EF_PERMANENT			0x00080000		// as in sv_snapshot.cpp: never sent to clients
#endif

static_assert( COOP_ENT_MAX_CLIENTS == MAX_CLIENTS, "coop_entnum.h mirrors MAX_CLIENTS" );
static_assert( COOP_ENT_MAX_NORMAL == ENTITYNUM_MAX_NORMAL, "coop_entnum.h mirrors ENTITYNUM_MAX_NORMAL" );
static_assert( COOP_SNAP_MAX_NUM == MAX_GENTITIES, "coop_snap.h entity numbers" );

#define COOP_SNAP_POOL_ENTS		( 16 * COOP_SNAP_MAX_NUM )
#define COOP_SNAP_POOL_PS		( 8 * COOP_SNAP_MAX_PS )
#define COOP_SNAP_WIRE_HEADER	( 1 + 4 + 3 * 2 + 3 * 4 + 4 )
#define COOP_EXTRAPOLATE_MS		250			// guest time runs at most this far past the newest snapshot
#define COOP_TIME_JUMP_MS		500			// further behind than this, the guest jumps to the host's time
#define COOP_TIME_SMOOTH		0.05		// how much of each snapshot's timing error the guest clock takes over
#define COOP_RATE_WINDOW_MS		400			// the host's clock rate is measured over at least this long
#define COOP_RATE_SLOW			0.9			// below this (twice in a row) the host runs a slow-mo: follow its rate
#define COOP_RATE_CATCHUP_MS	2000		// in a slow-mo the guest clock takes up its error over about this long

static cvar_t			*coop_snapshotBytes;
static coopSnapRing_t	txRing, rxRing;
static qboolean			txRingReady, rxRingReady;

// sending
static int				txFrameNum;			// never reset, so frame numbers stay unique across maps
static int				txAckedFrame = -1;
static int				txLastBuiltTime = -1;
static int				txLastWritten, txLastBudget;	// logging (CoopSnapshot_CheckStall)
static qboolean			txStallLogged;
static int				rxLastApplied, rxLastReceived, rxLastResult, rxNobaseCount;
static qboolean			rxStallLogged;

// receiving
#define COOP_RX_QUEUE			8			// blobs received since the last Coop_Frame
static byte				rxQueue[COOP_RX_QUEUE][COOP_MAX_MSGLEN];
static int				rxQueueLen[COOP_RX_QUEUE];
static int				rxQueueCount;
static int				rxDecodedFrame = -1;	// the newest frame decoded into rxRing (and acked)
static int				rxAppliedFrame = -1;
static int				rxAckFrame = -1;
static qboolean			rxSynced;			// a complete frame was applied in this map
static qboolean			rxNeedSweep;		// a frame was applied without a known previous one
static int				rxIncomingFrame;	// the frame being applied (logging)
static int				applyClients;

// the guest's cutscene buffer (coop_cutbuf.h): frames and stamped commands wait for our clock
static qboolean			cutBuffered;
static int				cutStampTime = -1;		// the host's time on the newest stamped command
static int				cutInterpTime = -1;		// sv.time of the last interpolated step
static int				cutInterpSteps, cutLateApplies;	// logging

// logging: how a host cutscene played here, buffered or not. "time" is our clock minus the host's time on
// the frame or command when we applied or ran it: the narrower its range, the closer to the host's timing
struct cutSpan_t {
	int		count, sum, lo, hi;
	void	Reset() { count = sum = 0; lo = 1 << 30; hi = -( 1 << 30 ); }
	void	Add( int v ) { count++; sum += v; lo = v < lo ? v : lo; hi = v > hi ? v : hi; }
	int		Avg() const { return count ? sum / count : 0; }
};
static qboolean			cutStatsOn;
static int				cutSkipped, cutLost;
static cutSpan_t		cutFrameTime, cutCmdTime;

// guest time follows the host's frames
static int				guestServerTime;
static int				guestServerTimeAt;	// Sys_Milliseconds() when guestServerTime was applied
static qboolean			guestHaveTime;
static double			guestOffset;		// host time - guestRate * Sys_Milliseconds(), smoothed: the guest's clock runs evenly (stutter on lifts)
static double			guestRate = 1.0;	// our clock's ms per real ms: < 1 while the host runs a scripted slow-mo (timescale)
static double			guestHostRate = 1.0;	// the host's measured clock rate, 1 unless it runs a slow-mo
static int				guestRateServer, guestRateAt;	// where the current rate window started
static double			guestRateLast;		// the previous window's rate
static qboolean			guestResync;		// the host's clock stood still (a pause): the next snapshot starts our clock afresh

// the partner's eye position (design 8): from the coop_snapshot header (and coop_view, older peers)
static vec3_t			peerView;
static qboolean			peerViewValid;
static qboolean			peerViewLogged;

// sender scratch
static entityState_t	gatherEs[COOP_SNAP_MAX_NUM];
static coopEntExtra_t	gatherEx[COOP_SNAP_MAX_NUM];
static playerState_t	gatherPs[COOP_SNAP_MAX_PS];
static int				gatherNums[COOP_SNAP_MAX_NUM];
static const uint8_t	*gatherEsP[COOP_SNAP_MAX_NUM], *gatherPsP[COOP_SNAP_MAX_NUM], *gatherExP[COOP_SNAP_MAX_NUM];
static byte				snapBlob[COOP_MAX_MSGLEN];
static byte				sweepPresent[MAX_GENTITIES];

void CoopSnapshot_Init( void ) {
	coop_snapshotBytes = Cvar_Get( "coop_snapshotBytes", "8000", 0 );	// snapshot bytes per packet (0: whatever fits)
}

static qboolean CoopSnapshot_EnsureRing( coopSnapRing_t *ring, qboolean *ready ) {
	if ( !*ready ) {
		*ready = (qboolean)CoopSnap_Init( ring, sizeof( entityState_t ), sizeof( playerState_t ),
			sizeof( coopEntExtra_t ), COOP_SNAP_POOL_ENTS, COOP_SNAP_POOL_PS );
		if ( !*ready ) {
			Com_Printf( "COOP: cannot allocate the snapshot ring\n" );
		}
	}
	return *ready;
}

static coopOwner_t CoopSnapshot_Self( void ) {
	return coop.role == COOP_ROLE_HOST ? COOP_OWNER_HOST : COOP_OWNER_GUEST;
}

static coopOwner_t CoopSnapshot_Partner( void ) {
	return coop.role == COOP_ROLE_HOST ? COOP_OWNER_GUEST : COOP_OWNER_HOST;
}

// host: the guest left our map (or comes back into it): its puppet and everything else it owned goes.
// The guest keeps the host's world as it is until it leaves the map itself.
static void CoopSnapshot_FreeGuestEntities( void ) {
	if ( coop.role != COOP_ROLE_HOST || !ge || !Coop_LocalMapRunning() ) {
		return;
	}
	int freed = 0;
	for ( int n = 1; n < ge->num_entities; n++ ) {
		if ( ge->Coop_EntityOwner( n ) == COOP_OWNER_GUEST ) {
			if ( n == 1 ) {
				Com_Printf( "COOP: the guest's puppet goes with the guest (link %d, ready gen %d)\n", coop.state, Coop_MapGen() );
			}
			ge->Coop_FreeEntity( n );
			freed++;
		}
	}
	if ( freed ) {
		Com_Printf( "COOP: removed %d guest entities\n", freed );
	}
}

static void CoopSnapshot_ResetTx( void ) {
	txAckedFrame = -1;
	txLastBuiltTime = -1;
	if ( txRingReady ) {
		CoopSnap_Clear( &txRing );
	}
}

static void CoopSnapshot_ResetRx( void ) {
	rxQueueCount = 0;
	rxDecodedFrame = -1;
	rxAppliedFrame = -1;
	cutBuffered = qfalse;
	cutStampTime = -1;
	cutInterpTime = -1;
	rxAckFrame = -1;
	rxSynced = qfalse;
	rxNeedSweep = qfalse;
	if ( rxRingReady ) {
		CoopSnap_Clear( &rxRing );
	}
	peerViewValid = qfalse;
	peerViewLogged = qfalse;
}

void CoopSnapshot_GuestReady( void ) {	// host: the guest (re)entered our map, both directions start over
	CoopSnapshot_FreeGuestEntities();
	CoopSnapshot_ResetTx();
	CoopSnapshot_ResetRx();
}

void CoopSnapshot_NewMap( void ) {		// guest: coop_map arrived
	guestHaveTime = qfalse;
	CoopSnapshot_ResetTx();
	CoopSnapshot_ResetRx();
}

void CoopSnapshot_LinkReset( void ) {
	CoopSnapshot_FreeGuestEntities();
	guestHaveTime = qfalse;
	CoopSnapshot_ResetTx();
	CoopSnapshot_ResetRx();
}

static qboolean CoopSnapshot_InWorld( void ) {	// both machines play the same map
	return coop.role == COOP_ROLE_HOST ? Coop_HostGuestInWorld() : Coop_GuestInWorld();
}

// ---------------------------------------------------------------- sending

static void CoopSnapshot_SwapEntityState( entityState_t *s ) {
	s->number = Coop_SwapEntNum( s->number );
	s->otherEntityNum = Coop_SwapEntNum( s->otherEntityNum );
	s->otherEntityNum2 = Coop_SwapEntNum( s->otherEntityNum2 );
	s->groundEntityNum = Coop_SwapEntNum( s->groundEntityNum );
	s->clientNum = Coop_SwapEntNum( s->clientNum );
}

// viewEntity and saberEntityNum use 0 for "none" (an NPC without a saber has 0): swapped, "none" would
// name the partner's puppet, and an NPC run here would carry the puppet around as its saber
static int CoopSnapshot_SwapEntNumOrNone( int n ) {
	return n == 0 ? 0 : Coop_SwapEntNum( n );
}

static void CoopSnapshot_SwapPlayerState( playerState_t *ps ) {
	ps->clientNum = Coop_SwapEntNum( ps->clientNum );
	ps->groundEntityNum = Coop_SwapEntNum( ps->groundEntityNum );
	ps->viewEntity = CoopSnapshot_SwapEntNumOrNone( ps->viewEntity );
	ps->saberEntityNum = CoopSnapshot_SwapEntNumOrNone( ps->saberEntityNum );
	ps->saberLockEnemy = Coop_SwapEntNum( ps->saberLockEnemy );
	ps->forceGripEntityNum = Coop_SwapEntNum( ps->forceGripEntityNum );
#ifndef JK2_MODE
	ps->forceDrainEntityNum = Coop_SwapEntNum( ps->forceDrainEntityNum );
#endif
#ifdef JK2_MODE
	ps->saberModel = NULL;		// a pointer into our memory; the receiver keeps its own (plan-M3 R1)
#else
	for ( int i = 0; i < MAX_SABERS; i++ ) {	// JA: saberInfo_t's names and models point into our memory; the receiver keeps its own
		saberInfo_t *saber = &ps->saber[i];
		saber->name = saber->fullName = saber->model = saber->skin = saber->brokenSaber1 = saber->brokenSaber2 = NULL;
	}
#endif
}

static int CoopSnapshot_Gather( void ) {
	const gentity_t *player = SV_GentityNum( 0 );
	const int playerSaber = ( player->inuse && player->client ) ? player->client->saberEntityNum : ENTITYNUM_NONE;
	const gentity_t *puppet = SV_GentityNum( 1 );	// its thrown saber is our local copy of the partner's (never sent)
	const int puppetSaber = ( puppet->inuse && puppet->client ) ? puppet->client->saberEntityNum : ENTITYNUM_NONE;
	const int limit = ge->num_entities < COOP_SNAP_MAX_NUM ? ge->num_entities : COOP_SNAP_MAX_NUM;
	const coopOwner_t self = CoopSnapshot_Self();
	int count = 0, psCount = 0;
	if ( !player->inuse || !player->client || ge->Coop_EntityOwner( 0 ) != self ) {
		static int logged;
		if ( logged++ < 5 ) {
			Com_Printf( "COOP: own player not sent (inuse %d client %d owner %d)\n", player->inuse, player->client != NULL, ge->Coop_EntityOwner( 0 ) );
		}
	}
	for ( int wire = 0; wire < limit; wire++ ) {
		const int n = Coop_SwapEntNum( wire );	// ascending wire numbers keep the input sorted
		if ( n == 1 || n >= limit ) {
			continue;	// entity 1 is the partner's puppet, never ours
		}
		gentity_t *ent = SV_GentityNum( n );
		if ( !ent->inuse || ( n == playerSaber && n != 0 ) || ( n == puppetSaber && n != 0 ) || ( ent->s.eFlags & EF_PERMANENT ) ) {	// no saber: 0
			continue;
		}
		const qboolean visible = (qboolean)( ent->linked && !( ent->svFlags & SVF_NOCLIENT ) );
		if ( !visible && !ent->client ) {
			// A func_usable a script switched off (cairn_bay: use r_light2) is SVF_NOCLIENT, yet its open areaportal
			// is what lets one see through the hangar door. It stays in the snapshot while it holds one, else the
			// partner never hears the count, frees its copy and keeps the portal shut: white where we see the bay.
			if ( !ent->linked || ge->Coop_EntityOwner( n ) != self ) {
				continue;
			}
			ge->Coop_GetEntityExtra( n, &gatherEx[count] );
			if ( gatherEx[count].areaPortalOpen <= 0 ) {
				continue;
			}
		}
		if ( ge->Coop_EntityOwner( n ) != self ) {
			continue;
		}
		if ( ent->client && psCount >= COOP_SNAP_MAX_PS ) {
			continue;
		}
		gatherEs[count] = ent->s;
		CoopSnapshot_SwapEntityState( &gatherEs[count] );
		ge->Coop_GetEntityExtra( n, &gatherEx[count] );
		gatherEx[count].ownerNum = Coop_SwapEntNum( gatherEx[count].ownerNum );
		gatherEx[count].enemyNum = Coop_SwapEntNum( gatherEx[count].enemyNum );
		if ( gatherEx[count].lookMode == 0 ) {	// LM_ENT: an entity; LM_INTEREST: an interest point's index
			gatherEx[count].lookTarget = Coop_SwapEntNum( gatherEx[count].lookTarget );
		}
		gatherPsP[count] = NULL;
		if ( ent->client ) {
			gatherPs[psCount] = *ent->client;
			CoopSnapshot_SwapPlayerState( &gatherPs[psCount] );
			gatherPsP[count] = (const uint8_t *)&gatherPs[psCount];
			psCount++;
		}
		gatherNums[count] = wire;
		gatherEsP[count] = (const uint8_t *)&gatherEs[count];
		gatherExP[count] = (const uint8_t *)&gatherEx[count];
		count++;
	}
	return count;
}

static void CoopSnapshot_WriteFloat( msg_t *msg, float f ) {
	int bits;
	memcpy( &bits, &f, 4 );
	MSG_WriteLong( msg, bits );
}

static void CoopSnapshot_WriteFrame( msg_t *msg ) {
	if ( !CoopSnapshot_InWorld() || sv.time == txLastBuiltTime || !CoopSnapshot_EnsureRing( &txRing, &txRingReady ) ) {
		return;	// one snapshot per game frame
	}
	if ( coop.role == COOP_ROLE_GUEST && !rxSynced ) {
		return;	// the guest sends its own entities once it has the host's world
	}
	int budget = Coop_MsgRoom( msg ) - COOP_SNAP_WIRE_HEADER;
	if ( coop_snapshotBytes->integer > 0 && budget > coop_snapshotBytes->integer ) {
		budget = coop_snapshotBytes->integer;
	}
	txLastBudget = budget;
	if ( budget < COOP_SNAP_HEADER + 64 ) {
		return;
	}
	coopSnapInput_t in;
	in.count = CoopSnapshot_Gather();
	in.nums = gatherNums;
	in.es = gatherEsP;
	in.ps = gatherPsP;
	in.ex = gatherExP;
	in.flags = ( coop.role == COOP_ROLE_HOST && coop_inCutscene->integer ) ? COOP_SNAPF_CUTSCENE : 0;
	coopSnapWriteInfo_t info;
	const int frameNum = ++txFrameNum;
	const int len = CoopSnap_Write( &txRing, frameNum, txAckedFrame, sv.time, &in, snapBlob, budget, &info );
	if ( len < 0 ) {
		Com_Printf( "COOP: snapshot %d not written (%d)\n", frameNum, len );
		return;
	}
	txLastBuiltTime = sv.time;
	txLastWritten = Sys_Milliseconds();
	if ( txStallLogged ) {
		txStallLogged = qfalse;
		Com_Printf( "COOP: snapshots sent again (frame %d)\n", frameNum );
	}
	const gentity_t *player = SV_GentityNum( 0 );
	MSG_WriteByte( msg, coop_snapshot );
	MSG_WriteLong( msg, Coop_MapGen() );
	MSG_WriteShort( msg, (int)sizeof( entityState_t ) );
	MSG_WriteShort( msg, (int)sizeof( playerState_t ) );
	MSG_WriteShort( msg, (int)sizeof( coopEntExtra_t ) );
	for ( int i = 0; i < 3; i++ ) {
		CoopSnapshot_WriteFloat( msg, ( player->inuse && player->client ) ? player->client->serverViewOrg[i] : 0.0f );
	}
	MSG_WriteLong( msg, len );
	MSG_WriteData( msg, snapBlob, len );
	if ( info.deferred && coop_debug->integer ) {
		Com_Printf( "COOP: snapshot %d: %d bytes, %d changes deferred\n", frameNum, len, info.deferred );
	}
}

qboolean CoopSnapshot_ParseAck( msg_t *msg ) {
	const int gen = MSG_ReadLong( msg );
	const int frame = MSG_ReadLong( msg );
	if ( gen == Coop_MapGen() ) {
		if ( frame < 0 ) {
			txAckedFrame = -1;
		} else if ( frame > txAckedFrame && frame <= txFrameNum ) {
			txAckedFrame = frame;
		}
	}
	return qtrue;
}

// ---------------------------------------------------------------- receiving

static void CoopSnapshot_WriteAck( msg_t *msg ) {
	if ( !CoopSnapshot_InWorld() || Coop_MsgRoom( msg ) < 9 ) {
		return;
	}
	MSG_WriteByte( msg, coop_snapack );
	MSG_WriteLong( msg, Coop_MapGen() );
	MSG_WriteLong( msg, rxAckFrame );
}

void CoopSnapshot_Write( msg_t *msg ) {
	if ( coop.role == COOP_ROLE_HOST || coop.role == COOP_ROLE_GUEST ) {
		CoopSnapshot_WriteAck( msg );		// 9 bytes, before the snapshot takes the rest of the budget
		CoopSnapshot_WriteFrame( msg );
	}
}

qboolean CoopSnapshot_Parse( msg_t *msg ) {
	const int gen = MSG_ReadLong( msg );
	const int esSize = MSG_ReadShort( msg );
	const int psSize = MSG_ReadShort( msg );
	const int exSize = MSG_ReadShort( msg );
	vec3_t view;
	for ( int i = 0; i < 3; i++ ) {
		const int bits = MSG_ReadLong( msg );
		memcpy( &view[i], &bits, 4 );
	}
	const int len = MSG_ReadLong( msg );
	if ( len < 0 || len > msg->cursize - msg->readcount ) {
		return qfalse;
	}
	const byte *blob = msg->data + msg->readcount;
	msg->readcount += len;
	if ( gen != Coop_MapGen() || !CoopSnapshot_InWorld() ) {
		return qtrue;	// another map: ignore
	}
	if ( esSize != (int)sizeof( entityState_t ) || psSize != (int)sizeof( playerState_t ) || exSize != (int)sizeof( coopEntExtra_t ) ) {
		static qboolean warned;
		if ( !warned ) {
			warned = qtrue;
			Com_Printf( "COOP: snapshot layout differs from this build (%d/%d/%d), snapshots ignored\n",
				esSize, psSize, exSize );
		}
		return qtrue;
	}
	if ( rxQueueCount == COOP_RX_QUEUE ) {	// Coop_Frame did not run for a while: lose the oldest, like a lost packet
		memmove( rxQueue[0], rxQueue[1], sizeof( rxQueue[0] ) * ( COOP_RX_QUEUE - 1 ) );
		memmove( rxQueueLen, rxQueueLen + 1, sizeof( rxQueueLen[0] ) * ( COOP_RX_QUEUE - 1 ) );
		rxQueueCount--;
	}
	memcpy( rxQueue[rxQueueCount], blob, len );	// Coop_Frame decodes them in order
	rxQueueLen[rxQueueCount++] = len;
	if ( rxSynced && Sys_Milliseconds() - rxLastReceived > COOP_HITCH_MS ) {
		Com_Printf( "COOP: partner snapshot gap %d ms\n", Sys_Milliseconds() - rxLastReceived );	// stutter reports
	}
	rxLastReceived = Sys_Milliseconds();
	VectorCopy( view, peerView );
	peerViewValid = qtrue;
	return qtrue;
}

static void CoopSnapshot_ApplyChange( void *, int num, int change, const uint8_t *es, const uint8_t *ps, const uint8_t *ex ) {
	if ( change == COOP_SNAPCHG_REMOVED ) {
		if ( num == 1 ) {
			// the partner's player only goes when the partner leaves our map (link reset, coop_ready, map change);
			// a frame without it is a fault on the other side, see its "own player not sent" log line
			static int logged;
			if ( logged++ < 5 ) {
				Com_Printf( "COOP: the partner's frame %d no longer has its player (applied %d), puppet kept\n", rxIncomingFrame, rxAppliedFrame );
			}
			return;
		}
		ge->Coop_FreeEntity( num );
		return;
	}
	static entityState_t	s;
	static playerState_t	p;
	static coopEntExtra_t	x;
	memcpy( &s, es, sizeof( s ) );
	memcpy( &x, ex, sizeof( x ) );
	if ( ps ) {
		memcpy( &p, ps, sizeof( p ) );
	}
	ge->Coop_ApplyEntity( num, &s, ps ? &p : NULL, &x );
}

static void CoopSnapshot_MarkPresent( void *, int num, int, const uint8_t *, const uint8_t *ps, const uint8_t * ) {
	if ( num >= 0 && num < MAX_GENTITIES ) {
		sweepPresent[num] = 1;
	}
	if ( ps ) {
		applyClients++;
	}
}

// partner entities we have (the guest: from its own map load) that the partner no longer has
static void CoopSnapshot_Sweep( int frameNum ) {
	memset( sweepPresent, 0, sizeof( sweepPresent ) );
	applyClients = 0;
	CoopSnap_ForEach( &rxRing, frameNum, CoopSnapshot_MarkPresent, NULL );
	const coopOwner_t partner = CoopSnapshot_Partner();
	const int limit = ge->num_entities;	// our own entities are skipped by the owner check below
	int removed = 0;
	for ( int n = 1; n < limit; n++ ) {
		gentity_t *ent = SV_GentityNum( n );
		if ( !ent->inuse || sweepPresent[n] || ( ent->s.eFlags & EF_PERMANENT ) ) {
			continue;
		}
		if ( !ent->client && ( !ent->linked || ( ent->svFlags & SVF_NOCLIENT ) ) ) {
			continue;	// unseen kinds (triggers, path corners...) are never in snapshots: keep them
		}
		if ( ge->Coop_EntityOwner( n ) != partner ) {
			continue;
		}
		if ( n == 1 ) {
			Com_Printf( "COOP: sweep keeps the partner's player\n" );
			continue;
		}
		if ( removed < 16 ) {	// which ones, for the next report (issue #21)
			coopEntExtra_t ex;
			ge->Coop_GetEntityExtra( n, &ex );
			Com_Printf( "COOP: sweep removes %d (%s)\n", n, ex.classname );
		}
		ge->Coop_FreeEntity( n );
		removed++;
	}
	if ( removed ) {
		Com_Printf( "COOP: removed %d entities the partner does not have\n", removed );
	}
}

// logging: frames from the partner stopped being applied (the M4+ manual sessions lost the guest's player)


static void CoopSnapshot_CheckStall( void ) {
	const int now = Sys_Milliseconds();
	if ( !CoopSnapshot_InWorld() || !rxSynced ) {
		return;
	}
	if ( now - rxLastApplied > 2000 && !rxStallLogged ) {
		rxStallLogged = qtrue;
		Com_Printf( "COOP: no partner snapshot applied for %d ms (last received %d ms ago, pending %d, last result %d, nobase %d, ack %d)\n",
			now - rxLastApplied, now - rxLastReceived, rxQueueCount, rxLastResult, rxNobaseCount, rxAckFrame );
	}
	if ( txLastBuiltTime >= 0 && now - txLastWritten > 2000 && !txStallLogged ) {	// after our first frame
		txStallLogged = qtrue;
		Com_Printf( "COOP: no snapshot sent for %d ms (sv.time %d, last built %d, budget %d, acked %d)\n",
			now - txLastWritten, sv.time, txLastBuiltTime, txLastBudget, txAckedFrame );
	}
}

// guest: our clock follows the host's, from the newest frame we have
static void CoopSnapshot_GuestClock( const coopSnapFrame_t *f ) {
	guestServerTime = f->serverTime;
	guestServerTimeAt = Sys_Milliseconds();
	const qboolean fresh = (qboolean)( !guestHaveTime || guestResync );		// a pause stood the host's clock still: follow it afresh
	guestResync = qfalse;
	if ( fresh ) {
		guestRate = guestHostRate = guestRateLast = 1.0;
		guestRateServer = guestServerTime;
		guestRateAt = guestServerTimeAt;
	} else if ( guestServerTimeAt - guestRateAt >= COOP_RATE_WINDOW_MS ) {
		// a scripted slow-mo on the host (timescale) slows its clock: run at its rate instead of
		// running ahead and standing until the next snapshot. One slow window can be a hitch, so two
		const double rate = (double)( guestServerTime - guestRateServer ) / ( guestServerTimeAt - guestRateAt );
		const double hostRate = ( rate < COOP_RATE_SLOW && guestRateLast < COOP_RATE_SLOW ) ? ( rate < 0.05 ? 0.05 : rate ) : 1.0;
		if ( ( hostRate < 1.0 ) != ( guestHostRate < 1.0 ) ) {
			Com_Printf( "COOP: host clock runs at %.2fx, following it\n", hostRate );
		}
		guestHostRate = hostRate;
		guestRateLast = rate;
		guestRateServer = guestServerTime;
		guestRateAt = guestServerTimeAt;
	}
	const double clock = guestRate * guestServerTimeAt + guestOffset;	// our clock when this snapshot came
	if ( fresh || guestHostRate >= 1.0 ) {
		if ( guestRate != 1.0 ) {	// back at the normal rate, no step in our clock
			guestOffset = clock - guestServerTimeAt;
			guestRate = 1.0;
		}
		const double offset = (double)guestServerTime - guestServerTimeAt;
		// snapshots arrive unevenly: follow their average, not each one, or our frames bunch up and stall
		guestOffset = ( fresh || fabs( offset - guestOffset ) > COOP_TIME_JUMP_MS ) ? offset : guestOffset + ( offset - guestOffset ) * COOP_TIME_SMOOTH;
	} else {
		// slow-mo: few snapshots, a step back would stand for step / rate; correct through the rate
		double err = guestServerTime - clock, at = clock;
		if ( fabs( err ) > COOP_TIME_JUMP_MS ) {
			at = guestServerTime;
			err = 0;
		}
		guestRate = guestHostRate + err / COOP_RATE_CATCHUP_MS;
		guestRate = guestRate < 0.05 ? 0.05 : guestRate > 1.0 ? 1.0 : guestRate;
		guestOffset = at - guestRate * guestServerTimeAt;
	}
	guestHaveTime = qtrue;
}

static void CoopSnapshot_ApplyFrame( int frameNum ) {
	rxIncomingFrame = frameNum;
	if ( cutStatsOn ) {
		if ( rxAppliedFrame >= 0 && frameNum - rxAppliedFrame < COOP_FRAME_BACKUP ) {
			for ( int n = rxAppliedFrame + 1; n < frameNum; n++ ) {
				CoopSnap_HasFrame( &rxRing, n ) ? cutSkipped++ : cutLost++;
			}
		}
		const coopSnapFrame_t *at = CoopSnap_Frame( &rxRing, frameNum );
		if ( at ) {
			cutFrameTime.Add( sv.time - at->serverTime );
		}
	}
	if ( CoopSnap_Diff( &rxRing, rxAppliedFrame, frameNum, CoopSnapshot_ApplyChange, NULL ) == 1 ) {
		rxNeedSweep = qtrue;
	}
	const coopSnapFrame_t *f = CoopSnap_Frame( &rxRing, frameNum );
	const qboolean complete = (qboolean)( f && ( f->flags & COOP_SNAPF_COMPLETE ) );
	if ( rxNeedSweep && complete ) {
		rxNeedSweep = qfalse;
		CoopSnapshot_Sweep( frameNum );
	}
	rxAppliedFrame = frameNum;
	rxLastApplied = Sys_Milliseconds();
	if ( rxStallLogged ) {
		rxStallLogged = qfalse;
		Com_Printf( "COOP: partner snapshots applied again (frame %d)\n", frameNum );
	}
	if ( rxSynced && !SV_GentityNum( 1 )->inuse ) {
		// the partner is in our map but its player is not here: ask for a full frame, it brings the player back
		static int lastAsk;
		if ( Sys_Milliseconds() - lastAsk > 1000 ) {
			lastAsk = Sys_Milliseconds();
			Com_Printf( "COOP: the partner's player is missing, asking for a full snapshot\n" );
			rxAckFrame = -1;
			rxAppliedFrame = -1;
		}
	}
	if ( !rxSynced && complete ) {
		rxSynced = qtrue;
		memset( sweepPresent, 0, sizeof( sweepPresent ) );
		applyClients = 0;
		const int ents = CoopSnap_ForEach( &rxRing, frameNum, CoopSnapshot_MarkPresent, NULL );
		if ( coop.role == COOP_ROLE_GUEST ) {
			Com_Printf( "COOP: world synced (%d entities, %d npcs)\n", ents, applyClients );
		} else {
			Com_Printf( "COOP: guest synced (%d entities, %d clients)\n", ents, applyClients );
		}
	}
}

// ---------------------------------------------------------------- guest: the cutscene buffer

struct cutEnt_t {
	int				num;
	const uint8_t	*es, *ps, *ex;
};
static cutEnt_t			cutFrom[COOP_SNAP_MAX_PS], cutTo[COOP_SNAP_MAX_PS];
static int				cutFromCount, cutToCount;

static void CoopSnapshot_CollectFrom( void *, int num, int, const uint8_t *es, const uint8_t *ps, const uint8_t *ex ) {
	if ( ps && num > 0 && cutFromCount < COOP_SNAP_MAX_PS ) {
		cutFrom[cutFromCount++] = { num, es, ps, ex };
	}
}

static void CoopSnapshot_CollectTo( void *, int num, int, const uint8_t *es, const uint8_t *ps, const uint8_t *ex ) {
	if ( ps && num > 0 && cutToCount < COOP_SNAP_MAX_PS ) {
		cutTo[cutToCount++] = { num, es, ps, ex };
	}
}

static void CoopSnapshot_Lerp( vec3_t a, const vec3_t b, float frac ) {
	for ( int k = 0; k < 3; k++ ) {
		a[k] += frac * ( b[k] - a[k] );
	}
}

static void CoopSnapshot_LerpAngles( vec3_t a, const vec3_t b, float frac ) {
	for ( int k = 0; k < 3; k++ ) {
		a[k] = LerpAngle( a[k], b[k], frac );
	}
}

// a frame is missing: the people (entities with a playerState) are put part of the way from the applied
// frame towards the next one. Everything else is the applied frame's own data again, so no event fires and
// no animation restarts; the next frame applies over it as usual (its records differ from the applied ones).
static void CoopSnapshot_Interpolate( int fromFrame, int toFrame, float frac ) {
	cutFromCount = cutToCount = 0;
	CoopSnap_ForEach( &rxRing, fromFrame, CoopSnapshot_CollectFrom, NULL );
	CoopSnap_ForEach( &rxRing, toFrame, CoopSnapshot_CollectTo, NULL );
	static entityState_t	s, sTo;
	static playerState_t	p, pTo;
	static coopEntExtra_t	x;
	for ( int i = 0, j = 0; i < cutFromCount && j < cutToCount; ) {
		if ( cutFrom[i].num != cutTo[j].num ) {
			cutFrom[i].num < cutTo[j].num ? i++ : j++;
			continue;
		}
		const cutEnt_t &from = cutFrom[i++], &to = cutTo[j++];
		memcpy( &p, from.ps, sizeof( p ) );
		memcpy( &pTo, to.ps, sizeof( pTo ) );
		if ( VectorCompare( p.origin, pTo.origin ) && VectorCompare( p.viewangles, pTo.viewangles ) ) {
			continue;
		}
		if ( !CoopCutBuf_CanBridge( p.origin, pTo.origin, ( ( p.eFlags ^ pTo.eFlags ) & EF_TELEPORT_BIT ) != 0 ) ) {
			continue;	// moved by the script between the shots: it stays put until the next frame
		}
		memcpy( &s, from.es, sizeof( s ) );
		memcpy( &sTo, to.es, sizeof( sTo ) );
		memcpy( &x, from.ex, sizeof( x ) );
		CoopSnapshot_Lerp( p.origin, pTo.origin, frac );
		CoopSnapshot_Lerp( s.pos.trBase, sTo.pos.trBase, frac );
		CoopSnapshot_Lerp( s.origin, sTo.origin, frac );
		CoopSnapshot_LerpAngles( p.viewangles, pTo.viewangles, frac );
		CoopSnapshot_LerpAngles( s.apos.trBase, sTo.apos.trBase, frac );
		CoopSnapshot_LerpAngles( s.angles, sTo.angles, frac );
		ge->Coop_ApplyEntity( from.num, &s, &p, &x );
	}
}

// guest in a cutscene: each frame is applied when our (held back) clock gets to its time
static void CoopSnapshot_PlayBuffered( void ) {
	int nums[COOP_FRAME_BACKUP], times[COOP_FRAME_BACKUP], count = 0;
	for ( int n = rxAppliedFrame + 1; n <= rxDecodedFrame && count < COOP_FRAME_BACKUP; n++ ) {
		const coopSnapFrame_t *f = CoopSnap_Frame( &rxRing, n );
		if ( f ) {
			nums[count] = n;
			times[count++] = f->serverTime;
		}
	}
	if ( !count ) {
		return;
	}
	if ( Sys_Milliseconds() - rxLastApplied > CoopCutBuf_ClampDelay( coop_cutsceneDelay->integer ) + COOP_CUTBUF_MAX_EXTRA_MS
		|| rxDecodedFrame - rxAppliedFrame >= COOP_FRAME_BACKUP - 4 ) {
		cutLateApplies++;	// never hold a frame for ever, nor let the applied one leave the ring
		CoopSnapshot_ApplyFrame( rxDecodedFrame );
		return;
	}
	const int pick = CoopCutBuf_PickFrame( times, count, sv.time );
	if ( pick >= 0 ) {
		cutInterpTime = -1;
		CoopSnapshot_ApplyFrame( nums[pick] );
		return;
	}
	if ( sv.time == cutInterpTime ) {
		return;
	}
	const coopSnapFrame_t *applied = CoopSnap_Frame( &rxRing, rxAppliedFrame );
	const float frac = CoopCutBuf_GapFraction( applied->serverTime, times[0], sv.time, Coop_FrameMsec( 1000 / ( sv_fps->integer > 0 ? sv_fps->integer : 20 ) ) );
	if ( frac > 0 ) {
		cutInterpTime = sv.time;
		cutInterpSteps++;
		CoopSnapshot_Interpolate( rxAppliedFrame, nums[0], frac );
	}
}

static void CoopSnapshot_Schedule( void ) {
	const coopSnapFrame_t *newest = CoopSnap_Frame( &rxRing, rxDecodedFrame );
	if ( !newest ) {
		return;
	}
	// on while the host's newest frame is a cutscene one, or a stamped command is newer than it (the host's
	// commands can come before its first cutscene frame); off once a frame after the last stamp is not
	const qboolean want = (qboolean)( coop.role == COOP_ROLE_GUEST && rxSynced && CoopCutBuf_ClampDelay( coop_cutsceneDelay->integer ) > 0
		&& ( ( newest->flags & COOP_SNAPF_CUTSCENE ) || cutStampTime >= newest->serverTime ) );
	const qboolean hostCut = (qboolean)( coop.role == COOP_ROLE_GUEST && ( newest->flags & COOP_SNAPF_CUTSCENE ) );
	if ( hostCut && !cutStatsOn ) {
		cutStatsOn = qtrue;
		cutSkipped = cutLost = 0;
		cutFrameTime.Reset();
		cutCmdTime.Reset();
	} else if ( !hostCut && cutStatsOn ) {
		cutStatsOn = qfalse;
		Com_Printf( "COOP: the host's cutscene here: %d frames applied (time %d..%d ms, avg %d), %d skipped, %d lost; "
			"%d stamped commands (time %d..%d ms, avg %d)\n", cutFrameTime.count, cutFrameTime.lo, cutFrameTime.hi, cutFrameTime.Avg(),
			cutSkipped, cutLost, cutCmdTime.count, cutCmdTime.lo, cutCmdTime.hi, cutCmdTime.Avg() );
	}
	if ( want != cutBuffered ) {
		cutBuffered = want;
		if ( want ) {
			cutInterpSteps = cutLateApplies = 0;
			Com_Printf( "COOP: cutscene buffer on (%d ms)\n", CoopCutBuf_ClampDelay( coop_cutsceneDelay->integer ) );
		} else {
			Com_Printf( "COOP: cutscene buffer off (%d interpolated steps, %d late frames)\n", cutInterpSteps, cutLateApplies );
		}
	}
	if ( !cutBuffered || rxAppliedFrame < 0 || !CoopSnap_HasFrame( &rxRing, rxAppliedFrame ) ) {
		if ( rxDecodedFrame != rxAppliedFrame ) {
			CoopSnapshot_ApplyFrame( rxDecodedFrame );	// as they come
		}
		return;
	}
	CoopSnapshot_PlayBuffered();
}

qboolean CoopSnapshot_Buffered( void ) {
	return (qboolean)( cutBuffered && coop.role == COOP_ROLE_GUEST && CoopSnapshot_InWorld() );
}

void CoopSnapshot_CommandRan( int hostTime ) {
	if ( cutStatsOn ) {
		cutCmdTime.Add( sv.time - hostTime );
	}
}

void CoopSnapshot_StampArrived( int hostTime ) {
	if ( hostTime > cutStampTime ) {
		cutStampTime = hostTime;
	}
}

void CoopSnapshot_Frame( void ) {
	CoopSnapshot_CheckStall();
	if ( !CoopSnapshot_InWorld() || !CoopSnapshot_EnsureRing( &rxRing, &rxRingReady ) ) {
		return;
	}
	if ( coop.role == COOP_ROLE_GUEST && !CoopCS_Synced() ) {
		return;	// keep them until the world can take them (configstrings first: plan-M3 R3)
	}
	// decode (and ack) every frame on arrival; when each is applied is CoopSnapshot_Schedule's
	const coopSnapFrame_t *newest = NULL;
	for ( int i = 0; i < rxQueueCount; i++ ) {
		int frameNum = -1;
		const int result = CoopSnap_Read( &rxRing, rxQueue[i], rxQueueLen[i], &frameNum );
		rxLastResult = result;
		if ( result == COOP_SNAP_NOBASE ) {
			rxNobaseCount++;
			rxAckFrame = -1;
			continue;
		}
		if ( result != COOP_SNAP_OK ) {
			Com_Printf( "COOP: bad snapshot (%d), asking for a full one\n", result );
			rxAckFrame = -1;
			continue;
		}
		rxAckFrame = rxDecodedFrame = frameNum;
		newest = CoopSnap_Frame( &rxRing, frameNum );
	}
	rxQueueCount = 0;
	if ( newest && coop.role == COOP_ROLE_GUEST ) {
		CoopSnapshot_GuestClock( newest );
	}
	CoopSnapshot_Schedule();
}

void CoopView_Write( msg_t * ) {
	// the partner's view travels in the coop_snapshot header both ways now (M4)
}

qboolean CoopView_Parse( msg_t *msg ) {
	const int gen = MSG_ReadLong( msg );
	vec3_t view;
	for ( int i = 0; i < 3; i++ ) {
		const int bits = MSG_ReadLong( msg );
		memcpy( &view[i], &bits, 4 );
	}
	if ( coop.role == COOP_ROLE_HOST && gen == Coop_MapGen() ) {
		VectorCopy( view, peerView );
		peerViewValid = qtrue;
	}
	return qtrue;
}

int Coop_WorldSynced( void ) {	// game import: the guest places itself next to Kyle once the host's world is in
	return CoopSnapshot_InWorld() && rxSynced;
}

qboolean Coop_PeerViewOrigin( vec3_t org ) {
	if ( !CoopSnapshot_InWorld() || !rxSynced || !peerViewValid ) {
		return qfalse;
	}
	if ( !peerViewLogged ) {
		peerViewLogged = qtrue;
		Com_Printf( "COOP: partner view added to snapshots\n" );
	}
	VectorCopy( peerView, org );
	return qtrue;
}

void CoopSnapshot_ClockResync( void ) {
	guestResync = qtrue;
}

// issue #24: while the shared clock is slowed (Force Speed, a script's slow-mo) the server frames shrink with it, so
// both machines still run, and send a snapshot for, a frame every 1000 / sv_fps real ms; at 0.25x one 50 ms frame took
// 200 ms and the partner got 5 snapshots a second. The host's rate is its timescale, the guest follows the host's
int Coop_FrameMsec( int frameMsec ) {
	if ( !CoopSnapshot_InWorld() ) {
		return frameMsec;
	}
	if ( coop.role == COOP_ROLE_HOST ) {
		return CoopCutBuf_FrameMs( frameMsec, com_timescale && com_timescale->value > 0 ? com_timescale->value : 1.0 );	// 0 is no scale
	}
	return ( coop.role == COOP_ROLE_GUEST && guestHaveTime ) ? CoopCutBuf_FrameMs( frameMsec, guestHostRate ) : frameMsec;
}

qboolean Coop_GuestAdvanceTime( int frameMsec ) {
	if ( coop.role != COOP_ROLE_GUEST || !guestHaveTime || !Coop_GuestInWorld() ) {
		return qfalse;
	}
	int target = (int)( guestRate * Sys_Milliseconds() + guestOffset );
	if ( target > guestServerTime + COOP_EXTRAPOLATE_MS ) {
		target = guestServerTime + COOP_EXTRAPOLATE_MS;	// the host's snapshots stopped: wait for them
	}
	if ( cutBuffered ) {
		target -= CoopCutBuf_HoldHostMs( CoopCutBuf_ClampDelay( coop_cutsceneDelay->integer ), guestHostRate );	// a cutscene plays from the buffer
	}
	if ( target - sv.time > COOP_TIME_JUMP_MS ) {
		// first snapshot or a long stall: jump instead of running hundreds of frames
		Com_Printf( "COOP: time jumps %d ms to the host's\n", target - sv.time );
		sv.time = target - frameMsec;
		re.G2API_SetTime( sv.time, G2T_SV_TIME );
	}
	// stutter reports: our time waits for the host's snapshots (they stopped coming)
	static int lastTime, lastMoved;
	const int now = Sys_Milliseconds();
	if ( target != lastTime ) {
		if ( lastMoved && now - lastMoved > COOP_HITCH_MS ) {
			Com_Printf( "COOP: time stood %d ms waiting for the host\n", now - lastMoved );
		}
		lastTime = target;
		lastMoved = now;
	}
	sv.timeResidual = target > sv.time ? target - sv.time : 0;	// ahead of the host: wait
	sv.timeResidualFraction = 0;
	return qtrue;
}

#else	// !COOP_GAME: no coop game exports

void		CoopSnapshot_Init( void ) {}
void		CoopSnapshot_GuestReady( void ) {}
void		CoopSnapshot_NewMap( void ) {}
void		CoopSnapshot_LinkReset( void ) {}
void		CoopSnapshot_Write( msg_t * ) {}
qboolean	CoopSnapshot_Parse( msg_t * ) { return qfalse; }
qboolean	CoopSnapshot_ParseAck( msg_t * ) { return qfalse; }
void		CoopSnapshot_Frame( void ) {}
qboolean	Coop_GuestAdvanceTime( int ) { return qfalse; }
int			Coop_FrameMsec( int frameMsec ) { return frameMsec; }
void		CoopSnapshot_ClockResync( void ) {}
qboolean	CoopSnapshot_Buffered( void ) { return qfalse; }
void		CoopSnapshot_StampArrived( int ) {}
void		CoopSnapshot_CommandRan( int ) {}
void		CoopView_Write( msg_t * ) {}
qboolean	CoopView_Parse( msg_t * ) { return qfalse; }
qboolean	Coop_PeerViewOrigin( vec3_t ) { return qfalse; }

#endif
