#include "coop_test.h"
#include "coop_owner.h"

static coopOwnerInput_t OwnerInput( int enemyPlayer, int currentOwner ) {
	coopOwnerInput_t in = {};
	in.enemyPlayer = enemyPlayer;
	in.forcedPlayer = -1;
	in.currentOwner = currentOwner;
	in.lastTransferTime = 0;
	in.now = 100000;
	return in;
}

COOP_TEST( owner_follows_the_enemy_player ) {
	coopOwnerInput_t in = OwnerInput( 1, 1 );
	CHECK_EQ( CoopOwner_Decide( &in ), 2 );
	in = OwnerInput( 0, 2 );
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
	in = OwnerInput( 0, 1 );
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
}
COOP_TEST( owner_without_player_enemy_is_host ) {
	coopOwnerInput_t in = OwnerInput( -1, 2 );
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
	in = OwnerInput( -1, 1 );
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
}
COOP_TEST( owner_scripted_and_allies_stay_host ) {
	coopOwnerInput_t in = OwnerInput( 1, 1 );
	in.scripted = 1;
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
	in = OwnerInput( 1, 1 );
	in.ally = 1;
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
	in = OwnerInput( 1, 2 );	// a script starts on a guest NPC: back at once, no hysteresis
	in.scripted = 1;
	in.lastTransferTime = in.now - 10;
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
}
COOP_TEST( owner_hysteresis_and_attacks_delay_changes ) {
	coopOwnerInput_t in = OwnerInput( 1, 1 );
	in.lastTransferTime = in.now - ( COOP_OWNER_HYSTERESIS_MS - 1 );
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
	in.lastTransferTime = in.now - COOP_OWNER_HYSTERESIS_MS;
	CHECK_EQ( CoopOwner_Decide( &in ), 2 );
	in.inAttack = 1;
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
}
COOP_TEST( owner_pull_all_and_death_go_home_at_once ) {
	coopOwnerInput_t in = OwnerInput( 1, 2 );
	in.pullAll = 1;
	in.inAttack = 1;
	in.lastTransferTime = in.now;
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
	in = OwnerInput( 1, 2 );
	in.dead = 1;
	in.lastTransferTime = in.now;
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
}
COOP_TEST( owner_forced_player_wins_over_enemy ) {
	coopOwnerInput_t in = OwnerInput( 0, 1 );
	in.forcedPlayer = 1;
	CHECK_EQ( CoopOwner_Decide( &in ), 2 );
	in = OwnerInput( 1, 2 );
	in.forcedPlayer = 0;
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
}
COOP_TEST( owner_driver_beats_ally_after_a_short_hold ) {
	coopOwnerInput_t in = OwnerInput( -1, 1 );	// the guest drives an ally (doom_comm's droid after a script's SET_PLAYER_TEAM)
	in.ally = 1;
	in.forcedPlayer = 1;
	in.driven = 1;
	in.lastTransferTime = in.now - COOP_OWNER_DRIVE_HOLD_MS;
	CHECK_EQ( CoopOwner_Decide( &in ), 2 );
	in.driven = 0;		// a saber lock does not beat ally
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
	in = OwnerInput( 1, 2 );	// the host drives it, the guest is its enemy: home after the short hold, not the hysteresis
	in.forcedPlayer = 0;
	in.driven = 1;
	in.inAttack = 1;
	in.lastTransferTime = in.now - COOP_OWNER_DRIVE_HOLD_MS;
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
}
COOP_TEST( owner_script_pulls_a_driven_npc_home ) {
	coopOwnerInput_t in = OwnerInput( -1, 2 );
	in.forcedPlayer = 1;
	in.driven = 1;
	in.scripted = 1;
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
	in.scripted = 0;
	in.currentOwner = 1;	// the script is done: back to the driver, not right after the pull (ping-pong)
	in.lastTransferTime = in.now - 10;
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
	in.lastTransferTime = in.now - COOP_OWNER_DRIVE_HOLD_MS + 1;
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
	in.lastTransferTime = in.now - COOP_OWNER_DRIVE_HOLD_MS;
	CHECK_EQ( CoopOwner_Decide( &in ), 2 );
	in.scripted = 1;		// pulled again at once: no hold for the script
	in.currentOwner = 2;
	in.lastTransferTime = in.now;
	CHECK_EQ( CoopOwner_Decide( &in ), 1 );
}
