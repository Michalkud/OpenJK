#include "g_headers.h"
#include "g_local.h"
#include "g_functions.h"
#include "g_navigator.h"
#include "g_coop.h"
#include "objectives.h"

// The coop test bot's body. It drives this machine's own player (entity 0) in place of a human, on the
// host and on the guest alike: walk to a point, look, fight what it sees, tap buttons, skip cutscenes.
// It decides nothing about where to go: an outside supervisor (tools/bot) reads the state file this
// writes, and sends console commands back through the command file.
//
//   bot_enable 1        the bot owns the player's input (default 0: nothing here runs)
//   bot_stateFile <f>   JSON state of this machine, rewritten every bot_stateMsec
//   bot_cmdFile <f>     when the file appears its text runs as console commands, then it is removed
//   bot_fight 1         shoot visible enemies in range
//   bot_skipcin 1       press use through cutscenes
//
// The usercmd is applied in the client (CL_CreateCmd -> game export Bot_UserCmd), so the view on screen
// follows the bot's aim.

extern bool		in_camera;
extern vec3_t	playerMins, playerMaxs;
extern CNavigator navigator;

static cvar_t	*bot_enable, *bot_stateFile, *bot_stateMsec, *bot_cmdFile, *bot_fight, *bot_skipcin, *bot_fightRange;

#define BOT_GOAL_NONE		0
#define BOT_GOAL_MOVING		1
#define BOT_GOAL_ARRIVED	2
#define BOT_GOAL_STUCK		3
static const char *botGoalNames[] = { "none", "moving", "arrived", "stuck" };

static struct {
	// goal
	int			goalStatus;
	vec3_t		goal;
	float		goalRadius;
	int			goalNode;			// nearest waypoint to the goal, NODE_NONE: go straight
	int			goalSetTime;
	vec3_t		progressFrom;		// where we were at progressTime (stuck detection)
	int			progressTime;
	int			hops;				// waypoints passed on the way
	char		how[16];			// "direct" / "nav" / "blind": how the current step is steered
	// look
	qboolean	lookSet;
	vec3_t		look;
	// taps: button held until time
	int			tapButtons[4];
	int			tapUntil[4];
	int			jumpUntil;
	int			crouchUntil;
	int			weapon;				// 0: leave it
	// fight
	int			enemy;				// entity we shoot at, ENTITYNUM_NONE
	int			shots;
	// the command the client picks up
	qboolean	cmdValid;
	vec3_t		cmdAngles;			// world view angles
	int			cmdForward, cmdRight, cmdUp, cmdButtons;
	// files
	int			nextStateTime, nextCmdTime;
	int			seq;
	char		lastEvent[128];
} bot;

static void Bot_Event( const char *fmt, ... ) {
	va_list ap;
	va_start( ap, fmt );
	Q_vsnprintf( bot.lastEvent, sizeof( bot.lastEvent ), fmt, ap );
	va_end( ap );
	gi.Printf( "BOT: %s\n", bot.lastEvent );
}

void G_CoopBotInit( void ) {
	bot_enable = gi.cvar( "bot_enable", "0", 0 );
	bot_stateFile = gi.cvar( "bot_stateFile", "", 0 );
	bot_stateMsec = gi.cvar( "bot_stateMsec", "250", 0 );
	bot_cmdFile = gi.cvar( "bot_cmdFile", "", 0 );
	bot_fight = gi.cvar( "bot_fight", "1", 0 );
	bot_fightRange = gi.cvar( "bot_fightRange", "1200", 0 );
	bot_skipcin = gi.cvar( "bot_skipcin", "1", 0 );
	memset( &bot, 0, sizeof( bot ) );
	bot.enemy = ENTITYNUM_NONE;
	bot.goalNode = NODE_NONE;
}

static qboolean Bot_On( void ) {
	return (qboolean)( bot_enable && bot_enable->integer && g_entities[0].inuse && g_entities[0].client );
}

// ---------------------------------------------------------------- navigation

static qboolean Bot_ClearWalk( gentity_t *self, const vec3_t from, const vec3_t to ) {
	trace_t tr;
	vec3_t mins, a, b;
	VectorCopy( playerMins, mins );
	mins[2] += 18;		// steps
	VectorCopy( from, a );
	VectorCopy( to, b );
	gi.trace( &tr, a, mins, playerMaxs, b, self->s.number, MASK_PLAYERSOLID, G2_NOCOLLIDE, 0 );
	return (qboolean)( tr.fraction >= 0.98f && !tr.startsolid );
}

static int Bot_NearestNode( gentity_t *self, const vec3_t point, qboolean needClear ) {
	const int count = navigator.GetNumNodes();
	int best = NODE_NONE, bestAny = NODE_NONE;
	float bestDist = 1e12f, bestAnyDist = 1e12f;
	for ( int i = 0; i < count; i++ ) {
		vec3_t pos;
		navigator.GetNodePosition( i, pos );
		const float d = DistanceSquared( pos, point );
		if ( d < bestAnyDist ) {
			bestAnyDist = d;
			bestAny = i;
		}
		if ( d < bestDist && d < 1024.0f * 1024.0f && Bot_ClearWalk( self, point, pos ) ) {
			bestDist = d;
			best = i;
		}
	}
	return ( best != NODE_NONE || needClear ) ? best : bestAny;
}

static void Bot_SetGoal( const vec3_t point, float radius ) {
	gentity_t *self = &g_entities[0];
	VectorCopy( point, bot.goal );
	bot.goalRadius = radius > 8 ? radius : 48;
	bot.goalStatus = BOT_GOAL_MOVING;
	bot.goalNode = Bot_NearestNode( self, point, qfalse );
	bot.goalSetTime = bot.progressTime = level.time;
	VectorCopy( self->currentOrigin, bot.progressFrom );
	bot.hops = 0;
	Q_strncpyz( bot.how, "direct", sizeof( bot.how ) );
}

// where to steer right now; qfalse: arrived
static void Bot_SteerPoint( gentity_t *self, vec3_t out ) {
	VectorCopy( bot.goal, out );
	if ( Bot_ClearWalk( self, self->currentOrigin, bot.goal ) ) {
		Q_strncpyz( bot.how, "direct", sizeof( bot.how ) );
		return;
	}
	int start = self->waypoint != WAYPOINT_NONE ? self->waypoint : self->lastWaypoint;
	if ( start == WAYPOINT_NONE || start < 0 ) {
		start = Bot_NearestNode( self, self->currentOrigin, qtrue );
	}
	if ( start == NODE_NONE || start < 0 || bot.goalNode == NODE_NONE ) {
		Q_strncpyz( bot.how, "blind", sizeof( bot.how ) );
		return;
	}
	vec3_t startPos;
	navigator.GetNodePosition( start, startPos );
	int next = start;
	if ( start != bot.goalNode ) {
		next = navigator.GetBestNode( start, bot.goalNode );
		if ( next == NODE_NONE || next < 0 ) {
			Q_strncpyz( bot.how, "blind", sizeof( bot.how ) );		// the graph does not connect them
			return;
		}
	}
	vec3_t nextPos;
	navigator.GetNodePosition( next, nextPos );
	Q_strncpyz( bot.how, "nav", sizeof( bot.how ) );
	static int lastStart = NODE_NONE;
	if ( start != lastStart ) {
		lastStart = start;
		bot.hops++;
	}
	const float toStartSq = DistanceHorizontalSquared( self->currentOrigin, startPos );
	if ( next != start && ( toStartSq < 40 * 40 || Bot_ClearWalk( self, self->currentOrigin, nextPos ) ) ) {
		VectorCopy( nextPos, out );
	} else if ( next == start && toStartSq < 40 * 40 ) {
		Q_strncpyz( bot.how, "blind", sizeof( bot.how ) );			// at the last node, the goal is not walkable from it
	} else {
		VectorCopy( startPos, out );
	}
}

// ---------------------------------------------------------------- fighting

static qboolean Bot_IsEnemy( gentity_t *self, gentity_t *ent ) {
	if ( !ent->inuse || !ent->client || ent == self || ent->health <= 0 || ent->s.number < 2 ) {
		return qfalse;
	}
	if ( ent->svFlags & SVF_NOCLIENT ) {
		return qfalse;
	}
	if ( ent->s.eFlags & EF_NODRAW ) {
		return qfalse;
	}
	return (qboolean)( ent->client->playerTeam == TEAM_ENEMY || ent->client->playerTeam == self->client->enemyTeam );
}

static void Bot_EyePos( gentity_t *self, vec3_t eye ) {
	VectorCopy( self->currentOrigin, eye );
	eye[2] += self->client->ps.viewheight;
}

static int Bot_PickEnemy( gentity_t *self, float *distOut ) {
	vec3_t eye;
	Bot_EyePos( self, eye );
	int best = ENTITYNUM_NONE;
	float bestDist = bot_fightRange->value * bot_fightRange->value;
	for ( int i = 2; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !Bot_IsEnemy( self, ent ) ) {
			continue;
		}
		const float d = DistanceSquared( ent->currentOrigin, self->currentOrigin );
		if ( d >= bestDist ) {
			continue;
		}
		vec3_t chest;
		VectorCopy( ent->currentOrigin, chest );
		chest[2] += 16;
		trace_t tr;
		gi.trace( &tr, eye, vec3_origin, vec3_origin, chest, self->s.number, MASK_SHOT, G2_NOCOLLIDE, 0 );
		if ( tr.fraction < 1.0f && tr.entityNum != i ) {
			continue;
		}
		bestDist = d;
		best = i;
	}
	if ( distOut ) {
		*distOut = (float)sqrt( bestDist );
	}
	return best;
}

// ---------------------------------------------------------------- the frame

static void Bot_AnglesTo( const vec3_t from, const vec3_t to, vec3_t angles ) {
	vec3_t dir;
	VectorSubtract( to, from, dir );
	vectoangles( dir, angles );
	angles[PITCH] = AngleNormalize180( angles[PITCH] );
	if ( angles[PITCH] > 85 ) angles[PITCH] = 85;
	if ( angles[PITCH] < -85 ) angles[PITCH] = -85;
	angles[ROLL] = 0;
}

static void Bot_Think( void ) {
	gentity_t *self = &g_entities[0];
	gclient_t *client = self->client;
	vec3_t eye, angles;
	Bot_EyePos( self, eye );
	VectorCopy( client->ps.viewangles, angles );
	angles[ROLL] = 0;
	int forward = 0, right = 0, up = 0, buttons = 0;
	qboolean aimed = qfalse;

	if ( in_camera ) {
		// a cutscene: a press of use (off, then on) asks to skip it
		if ( bot_skipcin->integer && ( level.time / 400 ) % 2 ) {
			buttons |= BUTTON_USE;
		}
	} else if ( self->health <= 0 ) {
		if ( ( level.time / 400 ) % 2 ) {
			buttons |= BUTTON_ATTACK;		// respawn / continue
		}
	} else {
		// moving
		vec3_t moveDir = { 0, 0, 0 };
		qboolean moving = qfalse;
		if ( bot.goalStatus == BOT_GOAL_MOVING ) {
			const float flat = (float)sqrt( DistanceHorizontalSquared( self->currentOrigin, bot.goal ) );
			const float dz = (float)fabs( self->currentOrigin[2] - bot.goal[2] );
			if ( flat <= bot.goalRadius && dz < 96 ) {
				bot.goalStatus = BOT_GOAL_ARRIVED;
				Bot_Event( "arrived at %.0f %.0f %.0f after %d ms (%d hops)", bot.goal[0], bot.goal[1], bot.goal[2],
					level.time - bot.goalSetTime, bot.hops );
			} else {
				vec3_t steer;
				Bot_SteerPoint( self, steer );
				VectorSubtract( steer, self->currentOrigin, moveDir );
				moveDir[2] = 0;
				VectorNormalize( moveDir );
				moving = qtrue;
				// stuck: under 48 units of travel in 4 seconds
				if ( level.time - bot.progressTime > 4000 ) {
					if ( Distance( self->currentOrigin, bot.progressFrom ) < 48 ) {
						bot.goalStatus = BOT_GOAL_STUCK;
						moving = qfalse;
						Bot_Event( "stuck at %.0f %.0f %.0f on the way to %.0f %.0f %.0f (%s, %.0f left)",
							self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2],
							bot.goal[0], bot.goal[1], bot.goal[2], bot.how, flat );
					}
					bot.progressTime = level.time;
					VectorCopy( self->currentOrigin, bot.progressFrom );
				} else if ( level.time - bot.progressTime > 1200 && Distance( self->currentOrigin, bot.progressFrom ) < 12
					&& level.time > bot.jumpUntil + 600 ) {
					bot.jumpUntil = level.time + 200;		// something low is in the way, or a door wants a push of use
					bot.tapButtons[3] = BUTTON_USE;
					bot.tapUntil[3] = level.time + 150;
				}
			}
		}

		// looking: an enemy, else the look point, else where we walk
		bot.enemy = ENTITYNUM_NONE;
		if ( bot_fight->integer ) {
			bot.enemy = Bot_PickEnemy( self, NULL );
		}
		if ( bot.enemy != ENTITYNUM_NONE ) {
			gentity_t *enemy = &g_entities[bot.enemy];
			vec3_t chest;
			VectorCopy( enemy->currentOrigin, chest );
			chest[2] += 12;
			Bot_AnglesTo( eye, chest, angles );
			const float yawOff = (float)fabs( AngleNormalize180( angles[YAW] - client->ps.viewangles[YAW] ) );
			const float pitchOff = (float)fabs( AngleNormalize180( angles[PITCH] - client->ps.viewangles[PITCH] ) );
			if ( yawOff < 6 && pitchOff < 6 ) {
				buttons |= BUTTON_ATTACK;
				bot.shots++;
			}
			aimed = qtrue;
		} else if ( bot.lookSet ) {
			Bot_AnglesTo( eye, bot.look, angles );
			aimed = qtrue;
		}
		if ( moving ) {
			vec3_t moveAngles;
			vectoangles( moveDir, moveAngles );
			if ( !aimed ) {
				angles[YAW] = moveAngles[YAW];
				angles[PITCH] = 0;
			}
			// the move in the view's frame
			const float rel = DEG2RAD( AngleNormalize180( moveAngles[YAW] - angles[YAW] ) );
			forward = (int)( 127 * cos( rel ) );
			right = (int)( -127 * sin( rel ) );
		}
		if ( level.time < bot.jumpUntil ) {
			up = 127;
		} else if ( level.time < bot.crouchUntil ) {
			up = -127;
		}
		for ( int i = 0; i < 4; i++ ) {
			if ( level.time < bot.tapUntil[i] ) {
				buttons |= bot.tapButtons[i];
			}
		}
	}

	VectorCopy( angles, bot.cmdAngles );
	bot.cmdForward = forward;
	bot.cmdRight = right;
	bot.cmdUp = up;
	bot.cmdButtons = buttons;
	bot.cmdValid = qtrue;
}

// game export, called by the client while it builds this frame's usercmd. viewangles are the client's
// (relative to delta_angles). qtrue: the bot filled the command.
qboolean G_Coop_BotUserCmd( usercmd_t *cmd, float *viewangles ) {
	if ( !Bot_On() || !bot.cmdValid ) {
		return qfalse;
	}
	const playerState_t *ps = &g_entities[0].client->ps;
	for ( int i = 0; i < 3; i++ ) {
		viewangles[i] = AngleNormalize180( bot.cmdAngles[i] - SHORT2ANGLE( ps->delta_angles[i] ) );
	}
	cmd->forwardmove = (signed char)bot.cmdForward;
	cmd->rightmove = (signed char)bot.cmdRight;
	cmd->upmove = (signed char)bot.cmdUp;
	cmd->buttons = bot.cmdButtons;
	if ( bot.weapon > 0 ) {
		cmd->weapon = (byte)bot.weapon;
	}
	return qtrue;
}

// ---------------------------------------------------------------- state and command files

static void Bot_JsonString( FILE *f, const char *s ) {
	fputc( '"', f );
	for ( ; s && *s; s++ ) {
		if ( *s == '"' || *s == '\\' ) {
			fputc( '\\', f );
			fputc( *s, f );
		} else if ( (unsigned char)*s >= 32 ) {
			fputc( *s, f );
		}
	}
	fputc( '"', f );
}

static unsigned Bot_Mix( unsigned h, int v ) {
	h ^= (unsigned)v + 0x9e3779b9u + ( h << 6 ) + ( h >> 2 );
	return h;
}

static void Bot_WriteState( void ) {
	gentity_t *self = &g_entities[0];
	gclient_t *client = self->client;
	char tmp[MAX_OSPATH];
	Com_sprintf( tmp, sizeof( tmp ), "%s.tmp", bot_stateFile->string );
	FILE *f = fopen( tmp, "wb" );
	if ( !f ) {
		return;
	}
	fprintf( f, "{\"seq\":%d,\"time\":%d,\"map\":", ++bot.seq, level.time );
	Bot_JsonString( f, level.mapname );
	fprintf( f, ",\"mode\":%d,\"partnerInWorld\":%d,\"inCamera\":%d", g_coopMode, G_CoopPartnerInWorld() ? 1 : 0, in_camera ? 1 : 0 );
	fprintf( f, ",\"origin\":[%.0f,%.0f,%.0f],\"angles\":[%.0f,%.0f],\"health\":%d,\"armor\":%d,\"weapon\":%d,\"waypoint\":%d,\"noclip\":%d",
		self->currentOrigin[0], self->currentOrigin[1], self->currentOrigin[2],
		client->ps.viewangles[PITCH], client->ps.viewangles[YAW],
		self->health, client->ps.stats[STAT_ARMOR], client->ps.weapon, self->waypoint, client->noclip ? 1 : 0 );
	fprintf( f, ",\"goal\":{\"status\":\"%s\",\"point\":[%.0f,%.0f,%.0f],\"dist\":%.0f,\"how\":\"%s\",\"hops\":%d,\"age\":%d}",
		botGoalNames[bot.goalStatus], bot.goal[0], bot.goal[1], bot.goal[2],
		bot.goalStatus ? Distance( self->currentOrigin, bot.goal ) : 0.0f, bot.how, bot.hops,
		bot.goalStatus ? level.time - bot.goalSetTime : 0 );
	fprintf( f, ",\"enemy\":%d,\"shots\":%d,\"lastEvent\":", bot.enemy == ENTITYNUM_NONE ? -1 : bot.enemy, bot.shots );
	Bot_JsonString( f, bot.lastEvent );

	// the partner as this machine sees it
	gentity_t *partner = G_PlayerNum( 1 );
	if ( partner ) {
		fprintf( f, ",\"partner\":{\"origin\":[%.0f,%.0f,%.0f],\"health\":%d}",
			partner->currentOrigin[0], partner->currentOrigin[1], partner->currentOrigin[2], partner->health );
	}

	// enemies near us, nearest first is not needed: the supervisor sorts
	fprintf( f, ",\"enemies\":[" );
	int listed = 0, npcAlive = 0, enemyAlive = 0;
	unsigned npcHash = 0, moverHash = 0;
	int movers = 0;
	for ( int i = 2; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse ) {
			continue;
		}
		if ( ent->s.eType == ET_MOVER ) {
			// a digest both machines can compare: where every mover is, whatever its entity number
			unsigned h = 17;
			h = Bot_Mix( h, (int)floor( ent->currentOrigin[0] / 16 + 0.5f ) );
			h = Bot_Mix( h, (int)floor( ent->currentOrigin[1] / 16 + 0.5f ) );
			h = Bot_Mix( h, (int)floor( ent->currentOrigin[2] / 16 + 0.5f ) );
			h = Bot_Mix( h, (int)floor( ent->absmin[0] / 16 + 0.5f ) );
			h = Bot_Mix( h, (int)floor( ent->absmin[1] / 16 + 0.5f ) );
			moverHash += h;
			movers++;
			continue;
		}
		if ( !ent->client || ent->health <= 0 || !ent->NPC ) {
			continue;
		}
		npcAlive++;
		npcHash += Bot_Mix( 23, ent->client->playerTeam ) * 31u + (unsigned)( ent->NPC_type ? ent->NPC_type[0] : 0 );
		if ( !Bot_IsEnemy( self, ent ) ) {
			continue;
		}
		enemyAlive++;
		const float d = Distance( ent->currentOrigin, self->currentOrigin );
		if ( d < 1500 && listed < 12 ) {
			fprintf( f, "%s{\"num\":%d,\"type\":", listed ? "," : "", i );
			Bot_JsonString( f, ent->NPC_type ? ent->NPC_type : ent->classname );
			fprintf( f, ",\"dist\":%.0f,\"health\":%d,\"origin\":[%.0f,%.0f,%.0f]}", d, ent->health,
				ent->currentOrigin[0], ent->currentOrigin[1], ent->currentOrigin[2] );
			listed++;
		}
	}
	fprintf( f, "]" );

	// objectives shown to the player
	unsigned objHash = 0;
	fprintf( f, ",\"objectives\":[" );
	int shown = 0;
	for ( int i = 0; i < MAX_MISSION_OBJ; i++ ) {
		const objectives_t *obj = &level.clients[0].sess.mission_objectives[i];
		if ( !obj->display ) {
			continue;
		}
		fprintf( f, "%s{\"id\":%d,\"status\":%d}", shown++ ? "," : "", i, obj->status );
		objHash = Bot_Mix( objHash, i * 4 + obj->status );
	}
	fprintf( f, "]" );
	fprintf( f, ",\"digest\":{\"npcAlive\":%d,\"enemyAlive\":%d,\"npcHash\":%u,\"movers\":%d,\"moverHash\":%u,\"objHash\":%u}",
		npcAlive, enemyAlive, npcHash, movers, moverHash, objHash );
	fprintf( f, "}\n" );
	fclose( f );
	rename( tmp, bot_stateFile->string );
}

static void Bot_ReadCommands( void ) {
	FILE *f = fopen( bot_cmdFile->string, "rb" );
	if ( !f ) {
		return;
	}
	static char text[8192];
	const size_t len = fread( text, 1, sizeof( text ) - 2, f );
	fclose( f );
	remove( bot_cmdFile->string );
	if ( !len ) {
		return;
	}
	text[len] = '\n';
	text[len + 1] = 0;
	gi.SendConsoleCommand( text );
}

void G_CoopBotFrame( void ) {
	if ( !bot_enable ) {
		return;
	}
	if ( bot_cmdFile->string[0] && level.time >= bot.nextCmdTime ) {
		bot.nextCmdTime = level.time + 50;
		Bot_ReadCommands();
	}
	if ( !Bot_On() ) {
		bot.cmdValid = qfalse;
		return;
	}
	Bot_Think();
	// the state file is on real time: the level's clock stops in places, the supervisor must still see us alive
	const int now = gi.Milliseconds();
	if ( bot_stateFile->string[0] && now >= bot.nextStateTime ) {
		bot.nextStateTime = now + ( bot_stateMsec->integer > 20 ? bot_stateMsec->integer : 20 );
		Bot_WriteState();
	}
}

// ---------------------------------------------------------------- console

// bot_goto <x> <y> <z> [radius]
void G_CoopBotGoto_f( void ) {
	if ( gi.argc() < 4 ) {
		gi.Printf( "usage: bot_goto <x> <y> <z> [radius]\n" );
		return;
	}
	vec3_t point = { (float)atof( gi.argv( 1 ) ), (float)atof( gi.argv( 2 ) ), (float)atof( gi.argv( 3 ) ) };
	Bot_SetGoal( point, gi.argc() > 4 ? (float)atof( gi.argv( 4 ) ) : 48 );
	Bot_Event( "goto %.0f %.0f %.0f radius %.0f (goal node %d)", point[0], point[1], point[2], bot.goalRadius, bot.goalNode );
}

// bot_look <x> <y> <z>, bot_look off
void G_CoopBotLook_f( void ) {
	if ( gi.argc() < 4 ) {
		bot.lookSet = qfalse;
		return;
	}
	VectorSet( bot.look, (float)atof( gi.argv( 1 ) ), (float)atof( gi.argv( 2 ) ), (float)atof( gi.argv( 3 ) ) );
	bot.lookSet = qtrue;
}

// bot_tap <use|attack|alt|force|jump|crouch> [msec]
void G_CoopBotTap_f( void ) {
	const char *what = gi.argv( 1 );
	const int msec = gi.argc() > 2 ? atoi( gi.argv( 2 ) ) : 150;
	int button = 0;
	if ( !Q_stricmp( what, "use" ) ) button = BUTTON_USE;
	else if ( !Q_stricmp( what, "attack" ) ) button = BUTTON_ATTACK;
	else if ( !Q_stricmp( what, "alt" ) ) button = BUTTON_ALT_ATTACK;
	else if ( !Q_stricmp( what, "force" ) ) button = BUTTON_USE_FORCE;
	else if ( !Q_stricmp( what, "jump" ) ) { bot.jumpUntil = level.time + msec; return; }
	else if ( !Q_stricmp( what, "crouch" ) ) { bot.crouchUntil = level.time + msec; return; }
	else {
		gi.Printf( "usage: bot_tap <use|attack|alt|force|jump|crouch> [msec]\n" );
		return;
	}
	int slot = 0;
	for ( int i = 0; i < 4; i++ ) {
		if ( level.time >= bot.tapUntil[i] ) {
			slot = i;
			break;
		}
	}
	bot.tapButtons[slot] = button;
	bot.tapUntil[slot] = level.time + msec;
}

// bot_stop: no goal, no look point
void G_CoopBotStop_f( void ) {
	bot.goalStatus = BOT_GOAL_NONE;
	bot.lookSet = qfalse;
}

// bot_weapon <n> (0: leave it)
void G_CoopBotWeapon_f( void ) {
	bot.weapon = atoi( gi.argv( 1 ) );
}

// bot_dump <file>: every entity of this machine as JSON lines (route authoring, comparing the two machines)
void G_CoopBotDump_f( void ) {
	if ( gi.argc() < 2 ) {
		gi.Printf( "usage: bot_dump <file>\n" );
		return;
	}
	FILE *f = fopen( gi.argv( 1 ), "wb" );
	if ( !f ) {
		gi.Printf( "bot_dump: cannot write %s\n", gi.argv( 1 ) );
		return;
	}
	int count = 0;
	for ( int i = 0; i < globals.num_entities; i++ ) {
		gentity_t *ent = &g_entities[i];
		if ( !ent->inuse ) {
			continue;
		}
		vec3_t center;
		VectorAdd( ent->absmin, ent->absmax, center );
		VectorScale( center, 0.5f, center );
		fprintf( f, "{\"num\":%d,\"owner\":%d,\"classname\":", i, G_CoopOwner( ent ) );
		Bot_JsonString( f, ent->classname );
		fprintf( f, ",\"targetname\":" );
		Bot_JsonString( f, ent->targetname );
		fprintf( f, ",\"target\":" );
		Bot_JsonString( f, ent->target );
		fprintf( f, ",\"target2\":" );
		Bot_JsonString( f, ent->target2 );
		fprintf( f, ",\"message\":" );
		Bot_JsonString( f, ent->message );
		fprintf( f, ",\"npcType\":" );
		Bot_JsonString( f, ent->NPC_type );
		fprintf( f, ",\"origin\":[%.0f,%.0f,%.0f],\"center\":[%.0f,%.0f,%.0f],\"size\":[%.0f,%.0f,%.0f]",
			ent->currentOrigin[0], ent->currentOrigin[1], ent->currentOrigin[2], center[0], center[1], center[2],
			ent->absmax[0] - ent->absmin[0], ent->absmax[1] - ent->absmin[1], ent->absmax[2] - ent->absmin[2] );
		fprintf( f, ",\"eType\":%d,\"health\":%d,\"spawnflags\":%d,\"svFlags\":%d,\"contents\":%d,\"isClient\":%d,\"team\":%d}\n",
			ent->s.eType, ent->health, ent->spawnflags, ent->svFlags, ent->contents, ent->client ? 1 : 0,
			ent->client ? ent->client->playerTeam : -1 );
		count++;
	}
	const int nodes = navigator.GetNumNodes();
	for ( int i = 0; i < nodes; i++ ) {
		vec3_t pos;
		navigator.GetNodePosition( i, pos );
		fprintf( f, "{\"node\":%d,\"origin\":[%.0f,%.0f,%.0f]}\n", i, pos[0], pos[1], pos[2] );
	}
	fclose( f );
	gi.Printf( "BOT: dumped %d entities and %d waypoints to %s\n", count, nodes, gi.argv( 1 ) );
}
