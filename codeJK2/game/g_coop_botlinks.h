#pragma once
// Extra links between the pieces of the level's waypoint graph (the coop test bot): crouch passages, drops, jumps,
// lifts. Measured from the level's geometry once per level, learnt from walks, and sent back from the supervisor's
// memory. Directed: a drop goes down only.
#include "../../code/coop/coop_move.h"

#define BOT_MAX_LINKS 2048

typedef struct {
	short	from, to;		// waypoints; directed
	byte	kind;			// coopLinkKind_t
	byte	needForce;		// FP_LEVITATION level needed
	byte	source;			// 0 measured, 1 learnt from a walk, 2 from memory
	short	mover;			// RIDE: the lift's entity number, else -1
	float	cost;
	vec3_t	takeoff;		// JUMP/DROP: the edge to leave from; WALK/CROUCH: the from waypoint, or a point beside the line to pass first
	int		ok, fail;		// walks across it (this level and memory)
} botLink_t;

void		BotLinks_Build( gentity_t *self );			// once per level: when the map name or the waypoint count changes
int			BotLinks_Num( void );
botLink_t	*BotLinks_At( int i );
int			BotLinks_From( int node, int *out, int max );	// indexes of links leaving a waypoint
botLink_t	*BotLinks_Find( int from, int to );
botLink_t	*BotLinks_Add( int from, int to, coopLinkKind_t kind, int needForce, int mover, float cost, const vec3_t takeoff, int source );
void		BotLinks_Note( botLink_t *link, qboolean ok );
int			BotLinks_Pieces( qboolean withLinks, int forceLevel );	// connected pieces of the graph (doors ignored)
void		BotLinks_Write( FILE *f );					// JSON lines {"from","to","kind","need","source","mover","cost","takeoff","ok","fail","a","b"}
int			BotLinks_Version( void );					// changes whenever the table does
int			BotLinks_FromPoint( gentity_t *self, const vec3_t point, int forceLevel, botLink_t *out, int max );	// measured from a spot off the graph
void		BotLinks_MoverTop( const gentity_t *ent, int stop, vec3_t top );	// a lift's top centre at stop 0 (pos1) or 1 (pos2), origin height
void		BotLinks_Probe( gentity_t *self, int a, int b );	// prints the measuring between two waypoints
