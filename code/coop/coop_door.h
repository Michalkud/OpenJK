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
	COOP_DOOR_FIRED_ONLY		// only a trigger, button or script elsewhere opens it
} coopDoorVerdict_t;

typedef struct {
	int		spawnflags;
	int		svFlags;
	int		moverState;			// 0 POS1, 1 POS2, 2 1TO2, 3 2TO1 (moverState_t order)
	int		startOpen;			// MOVER_START_ON style: POS1 is the open position
	int		hasTouchTrigger;	// a trigger_door owned by the team master exists
	int		health;				// > 0: it can be shot open
	int		hasGoodieKey;		// this player carries INV_GOODIE_KEY
	int		canForcePush;		// this player has Force push or pull
} coopDoorInput_t;

coopDoorVerdict_t CoopDoor_Verdict( const coopDoorInput_t *in );
// 1: the player can get through now: open, on its way, or opens by the player's own action
int CoopDoor_Passable( coopDoorVerdict_t v );
// plain words for logs and the dashboard; never NULL
const char *CoopDoor_Words( coopDoorVerdict_t v );

// A trigger_multiple / trigger_once that targets a door opens it for a player walking up when it fires on touch
// (not NPCONLY 16, not FIRE_BUTTON 8), is active, and lies within `reach` of the door (gap: the distance between
// their boxes, 0 when they overlap). A USE_BUTTON (4) one counts only when a press of use up against the door
// fires it: `pressedAtDoor` (the trigger takes in a player standing at the middle of either face of the door).
// Otherwise it is a switch beside the door (cairn_bay t399's panel), and the door is one "a switch, trigger or
// script elsewhere opens".
#define COOP_DOOR_TRIGGER_REACH		64.0f
int CoopDoor_WalkInTrigger( int triggerSpawnflags, int triggerInactive, float gap, int pressedAtDoor );

// 1: a player standing up against the middle of either face of the door (its thin side across, on its floor) is
// inside the trigger's box; that is where the bot stands when a door holds it up
int CoopDoor_TriggerAtDoorFace( const float doorMins[3], const float doorMaxs[3], const float trigMins[3], const float trigMaxs[3] );
