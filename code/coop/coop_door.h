#pragma once
// Whether a player can get through a door now, and why not (bot planning, level facts). Pure module: no engine
// headers (unit tested), compiled into the JK2 game DLL. Flag values are g_mover.cpp's.

#define COOP_MOVER_FORCE_ACTIVATE	2
#define COOP_MOVER_LOCKED			16
#define COOP_MOVER_GOODIE			32
#define COOP_MOVER_PLAYER_USE		64
#define COOP_SVF_INACTIVE			0x00000002

typedef enum {
	COOP_DOOR_OPEN,
	COOP_DOOR_MOVING,			// on its way: wait, do not re-plan
	COOP_DOOR_APPROACH,			// opens when a player walks up (its trigger_door)
	COOP_DOOR_USE,				// opens with the use key
	COOP_DOOR_SHOOT,			// opens when shot (has health)
	COOP_DOOR_FORCE,			// opens with Force push or pull, and this player has it
	COOP_DOOR_NEED_KEY,			// a goodie key door and this player has no key
	COOP_DOOR_LOCKED,			// something else unlocks it (panel, script)
	COOP_DOOR_INACTIVE,			// switched off until a script turns it on
	COOP_DOOR_FIRED_ONLY,		// only a trigger, button or script elsewhere opens it
	COOP_DOOR_SWITCH			// a use switch beside it opens it, and the bot goes and presses it (passable;
								// appended: the tools read 0-5 as passable by number)
} coopDoorVerdict_t;
#define COOP_DOOR_LAST_VERDICT	COOP_DOOR_SWITCH

typedef struct {
	int		spawnflags;
	int		svFlags;
	int		moverState;			// 0 POS1, 1 POS2, 2 1TO2, 3 2TO1 (moverState_t order)
	int		startOpen;			// MOVER_START_ON style: POS1 is the open position
	int		hasTouchTrigger;	// a trigger_door owned by the team master exists
	int		health;				// > 0: it can be shot open
	int		hasGoodieKey;		// this player carries INV_GOODIE_KEY
	int		canForcePush;		// this player has Force push or pull
	int		hasSwitch;			// a use switch near it fires it and the bot may try it now (CoopDoor_PickSwitch):
								// a fired-only door is COOP_DOOR_SWITCH
} coopDoorInput_t;

coopDoorVerdict_t CoopDoor_Verdict( const coopDoorInput_t *in );
// 1: the player can get through now: open, on its way, or opens by the player's own action
int CoopDoor_Passable( coopDoorVerdict_t v );
// plain words for logs and the dashboard; never NULL
const char *CoopDoor_Words( coopDoorVerdict_t v );

// A trigger_multiple / trigger_once that targets a door opens it for a player walking up when it fires on touch
// (not USE_BUTTON 4, not FIRE_BUTTON 8, not NPCONLY 16), is active, and lies within `reach` of the door (gap: the
// distance between their boxes, 0 when they overlap). A use-button trigger is a switch, wherever it lies (at the
// door's face, or beside it as cairn_bay t399's panel): the bot walks into it and presses use (COOP_DOOR_SWITCH).
#define COOP_DOOR_TRIGGER_REACH		64.0f
int CoopDoor_WalkInTrigger( int triggerSpawnflags, int triggerInactive, float gap );

// A door that only something elsewhere opens (COOP_DOOR_FIRED_ONLY) may have a use switch near it: a
// trigger_multiple / trigger_once with USE_BUTTON (4) that targets the door, directly or through a target_relay.
// The bot walks into it and presses use (COOP_DOOR_SWITCH). Locked doors are left out: a switch's use unlocks one
// (artus_detention), but no run has shown the bots unlock one yet.
#define COOP_DOOR_SWITCH_REACH		256.0f		// the switch's box lies this close to the door's
#define COOP_DOOR_SWITCH_CLIMB		48.0f		// and takes in a player standing within this of the door's floor
typedef struct {
	float	mins[3], maxs[3];		// the trigger's box
	int		spawnflags;
	int		inactive;				// SVF_INACTIVE, or no longer a trigger (a used trigger_once)
	int		viaRelay;				// fires the door through a target_relay
} coopDoorSwitch_t;
// 1: a trigger with these flags fires on a player's use press: USE_BUTTON, not FIRE_BUTTON (8) or NPCONLY (16), on
int CoopDoor_SwitchUsable( int spawnflags, int inactive );
// the distance between two boxes (0 when they touch or overlap)
float CoopDoor_BoxGap( const float aMins[3], const float aMaxs[3], const float bMins[3], const float bMaxs[3] );
// the switches the bot may press for the door: the usable ones within COOP_DOOR_SWITCH_REACH whose box takes in a
// player near the door's floor (COOP_DOOR_SWITCH_CLIMB), nearest first (at the same distance a direct one before a
// relayed one, else as given). Writes their indexes to order (room for n); returns how many. The caller tries them in
// this order and keeps the first it finds a spot in to press from.
int CoopDoor_RankSwitches( const float doorMins[3], const float doorMaxs[3], const coopDoorSwitch_t *s, int n, int *order );
// the first of CoopDoor_RankSwitches; -1: none
int CoopDoor_PickSwitch( const float doorMins[3], const float doorMaxs[3], const coopDoorSwitch_t *s, int n );
// Where a player may stand to press the switch: points inside the trigger's box (4 in from its sides, on an 8 unit
// grid, at from's height), nearest to `from` first. The caller keeps the first a player fits at and walks to.
// Returns how many were written (at most max).
int CoopDoor_PressSpots( const float trigMins[3], const float trigMaxs[3], const float from[3], float out[][3], int max );
