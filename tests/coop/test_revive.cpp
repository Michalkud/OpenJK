#include "coop_test.h"
#include "coop_revive.h"

COOP_TEST( revive_waits_a_moment_for_a_free_spot ) {
	CHECK_EQ( CoopRevive_NoSpot( 0, 0, 0 ), COOP_REVIVE_WAIT_SPOT );
	CHECK_EQ( CoopRevive_NoSpot( COOP_REVIVE_NO_SPOT_MS - 1, 1, 1 ), COOP_REVIVE_WAIT_SPOT );
}
COOP_TEST( revive_onto_the_partner_after_the_moment ) {
	CHECK_EQ( CoopRevive_NoSpot( COOP_REVIVE_NO_SPOT_MS, 0, 0 ), COOP_REVIVE_NOW );
}
COOP_TEST( revive_waits_while_the_partner_is_in_danger ) {
	CHECK_EQ( CoopRevive_NoSpot( 5000, 1, 0 ), COOP_REVIVE_WAIT_DANGER );
	CHECK_EQ( CoopRevive_NoSpot( 5000, 0, 1 ), COOP_REVIVE_WAIT_ONTO );
	CHECK_EQ( CoopRevive_NoSpot( 5000, 1, 1 ), COOP_REVIVE_WAIT_ONTO );
}
COOP_TEST( revive_wait_ends_for_good ) {
	// artus_topside: hits on the corpse next to Kyle kept a danger spot fresh, the guest stayed dead 76 s
	CHECK_EQ( CoopRevive_NoSpot( COOP_REVIVE_WAIT_MAX_MS, 1, 0 ), COOP_REVIVE_WAITED_ENOUGH );
	CHECK_EQ( CoopRevive_NoSpot( COOP_REVIVE_WAIT_MAX_MS + 60000, 0, 1 ), COOP_REVIVE_WAITED_ENOUGH );
	CHECK( COOP_REVIVE_WAIT_MAX_MS < 60000 );
}
COOP_TEST( revive_wait_boundaries ) {
	// the moment ends at exactly COOP_REVIVE_NO_SPOT_MS: a hold applies from then on
	CHECK_EQ( CoopRevive_NoSpot( COOP_REVIVE_NO_SPOT_MS, 1, 0 ), COOP_REVIVE_WAIT_DANGER );
	CHECK_EQ( CoopRevive_NoSpot( COOP_REVIVE_NO_SPOT_MS, 0, 1 ), COOP_REVIVE_WAIT_ONTO );
	// the cap ends the hold at exactly COOP_REVIVE_WAIT_MAX_MS, not a moment before
	CHECK_EQ( CoopRevive_NoSpot( COOP_REVIVE_WAIT_MAX_MS - 1, 1, 0 ), COOP_REVIVE_WAIT_DANGER );
	CHECK_EQ( CoopRevive_NoSpot( COOP_REVIVE_WAIT_MAX_MS - 1, 0, 1 ), COOP_REVIVE_WAIT_ONTO );
	CHECK_EQ( CoopRevive_NoSpot( COOP_REVIVE_WAIT_MAX_MS - 1, 0, 0 ), COOP_REVIVE_NOW );
}
