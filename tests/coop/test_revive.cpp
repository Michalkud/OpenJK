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
COOP_TEST( revive_keeps_away_from_a_crusher ) {
	// artus_topside: atst 171 at 2524 1814 160 (box 136..408) stood on Kyle at 2503 1899 96, 2 s after his revive
	const float atst[3] = { 2524, 1814, 160 };
	const float kyle[3] = { 2503, 1899, 96 };
	CHECK( CoopRevive_NearCrusher( kyle, atst, 136, 408 ) );
	const float side[3] = { 2524 + COOP_CRUSHER_RADIUS - 1, 1814, 96 };
	CHECK( CoopRevive_NearCrusher( side, atst, 136, 408 ) );
	const float far[3] = { 2524 + COOP_CRUSHER_RADIUS, 1814, 96 };
	CHECK( !CoopRevive_NearCrusher( far, atst, 136, 408 ) );
	const float below[3] = { 2503, 1899, 136 - COOP_CRUSHER_BELOW };
	CHECK( !CoopRevive_NearCrusher( below, atst, 136, 408 ) );
	const float above[3] = { 2503, 1899, 408 };
	CHECK( !CoopRevive_NearCrusher( above, atst, 136, 408 ) );
	// just inside its height range, at both ends
	const float justUnder[3] = { 2503, 1899, 136 - COOP_CRUSHER_BELOW + 1 };
	CHECK( CoopRevive_NearCrusher( justUnder, atst, 136, 408 ) );
	const float justAbove[3] = { 2503, 1899, 407 };
	CHECK( CoopRevive_NearCrusher( justAbove, atst, 136, 408 ) );
}
COOP_TEST( revive_crusher_awake_for_a_while ) {
	CHECK( !CoopRevive_CrusherAwake( 5000, 0 ) );
	CHECK( CoopRevive_CrusherAwake( 5000, 5000 ) );
	CHECK( CoopRevive_CrusherAwake( 5000 + COOP_CRUSHER_AWAKE_MS - 1, 5000 ) );
	CHECK( !CoopRevive_CrusherAwake( 5000 + COOP_CRUSHER_AWAKE_MS, 5000 ) );
	CHECK( !CoopRevive_CrusherAwake( 4000, 5000 ) );
}
