#include "coop_test.h"
#include "coop_tram.h"

// cairn_reactor (issue #27): the tram's rails, its start side and the far side (BSP: tram 564 1476 136, rails z 132-136,
// tram_crash10 at 1640 3000 80, the pit under the track down to z -1944)
static const float railsAtStart[3] = { 564, 1476, 136 };
static const float railsMidRide[3] = { 1442, 2044, 132 };
static const float crashed[3] = { 1640, 3320, -16 };
static const float onTram[3] = { 1600, 2700, 160 };			// riding it, before the crash
static const float atStart[3] = { 580, 1200, 160 };			// waiting at the start
static const float inPit[3] = { 1678, 3274, -1032 };		// falling with the tram
static const float farSide[3] = { 1640, 3200, 90 };			// on the ledge past the broken track
static const float laterRoom[3] = { 640, 3392, 1104 };		// el2's top, well past it

COOP_TEST( tram_crashed_by_the_tram_dropping_or_going ) {
	CHECK( !CoopTram_Crashed( 1, railsAtStart ) );
	CHECK( !CoopTram_Crashed( 1, railsMidRide ) );
	CHECK( CoopTram_Crashed( 1, crashed ) );
	CHECK( CoopTram_Crashed( 0, railsAtStart ) );		// the cleanup removed it
}

COOP_TEST( tram_start_side_is_the_hall_and_the_pit ) {
	CHECK( CoopTram_OnStartSide( atStart ) );
	CHECK( CoopTram_OnStartSide( onTram ) );
	CHECK( CoopTram_OnStartSide( inPit ) );
	CHECK( !CoopTram_OnStartSide( farSide ) );
	CHECK( !CoopTram_OnStartSide( laterRoom ) );
}

COOP_TEST( tram_one_dead_the_other_left_at_the_start_brings_it_back ) {
	const float living[1][3] = { { atStart[0], atStart[1], atStart[2] } };
	CHECK( CoopTram_Stuck( "cairn_reactor", 1, crashed, 1, 1, living ) );
	CHECK( CoopTram_Stuck( "CAIRN_REACTOR", 0, railsAtStart, 1, 1, living ) );
}

COOP_TEST( tram_survivor_still_falling_with_it_is_stuck_too ) {
	const float living[1][3] = { { inPit[0], inPit[1], inPit[2] } };
	CHECK( CoopTram_Stuck( "cairn_reactor", 1, crashed, 1, 1, living ) );
}

COOP_TEST( tram_a_survivor_on_the_far_side_keeps_the_revive ) {
	const float living[1][3] = { { farSide[0], farSide[1], farSide[2] } };
	CHECK( !CoopTram_Stuck( "cairn_reactor", 1, crashed, 1, 1, living ) );
	const float later[1][3] = { { laterRoom[0], laterRoom[1], laterRoom[2] } };
	CHECK( !CoopTram_Stuck( "cairn_reactor", 0, crashed, 1, 1, later ) );	// a death long after the ride
}

COOP_TEST( tram_nothing_before_the_crash_or_without_a_death_or_survivor ) {
	const float living[1][3] = { { atStart[0], atStart[1], atStart[2] } };
	CHECK( !CoopTram_Stuck( "cairn_reactor", 1, railsMidRide, 1, 1, living ) );	// the ride goes on: a revive on it
	CHECK( !CoopTram_Stuck( "cairn_reactor", 1, railsAtStart, 1, 1, living ) );	// not started
	CHECK( !CoopTram_Stuck( "cairn_reactor", 1, crashed, 0, 1, living ) );		// nobody dead
	CHECK( !CoopTram_Stuck( "cairn_reactor", 1, crashed, 1, 0, living ) );		// both dead: the reload of two dead players
}

COOP_TEST( tram_one_across_among_the_living_is_enough ) {
	const float living[2][3] = { { atStart[0], atStart[1], atStart[2] }, { farSide[0], farSide[1], farSide[2] } };
	CHECK( !CoopTram_Stuck( "cairn_reactor", 1, crashed, 1, 2, living ) );
}

COOP_TEST( tram_other_levels_are_left_alone ) {
	const float living[1][3] = { { atStart[0], atStart[1], atStart[2] } };
	CHECK( !CoopTram_Stuck( "artus_mine", 1, crashed, 1, 1, living ) );
	CHECK( !CoopTram_Stuck( NULL, 1, crashed, 1, 1, living ) );
}
