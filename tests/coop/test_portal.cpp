#include "coop_test.h"
#include "coop_portal.h"

COOP_TEST( portal_opens_and_closes_in_its_frame ) {
	int pair[2] = { -1, -1 };
	CoopPortal_Reset();
	CoopPortal_Linked( 5, 1, 2 );
	CHECK_EQ( CoopPortal_Adjust( 5, 1, 2, 1, pair ), 1 );
	CHECK_EQ( pair[0], 1 );
	CHECK_EQ( pair[1], 2 );
	CHECK_EQ( CoopPortal_Adjust( 5, 1, 2, 0, pair ), 1 );
	CHECK_EQ( CoopPortal_Adjust( 5, 1, 2, 0, pair ), 0 );	// never below zero
}
COOP_TEST( portal_of_a_door_first_seen_open ) {
	// kejim_base after a load: linked shut by the fresh map, then moved to its recess before the open came
	int pair[2] = { -1, -1 };
	CoopPortal_Reset();
	CoopPortal_Linked( 5, 1, 2 );
	CoopPortal_Linked( 5, 1, -1 );
	CHECK_EQ( CoopPortal_Adjust( 5, 1, -1, 1, pair ), 1 );
	CHECK_EQ( pair[0], 1 );
	CHECK_EQ( pair[1], 2 );
	CHECK_EQ( CoopPortal_Adjust( 5, 1, 2, 0, pair ), 1 );
	CHECK_EQ( pair[0], 1 );
	CHECK_EQ( pair[1], 2 );
}
COOP_TEST( portal_never_known_is_not_closed_later ) {
	int pair[2] = { -1, -1 };
	CoopPortal_Reset();
	CHECK_EQ( CoopPortal_Adjust( 5, 3, -1, 1, pair ), 0 );
	CHECK_EQ( CoopPortal_Adjust( 5, 3, 4, 0, pair ), 0 );
}
COOP_TEST( portal_closes_the_pair_it_opened ) {
	int pair[2] = { -1, -1 };
	CoopPortal_Reset();
	CHECK_EQ( CoopPortal_Adjust( 5, 1, 2, 1, pair ), 1 );
	CHECK_EQ( CoopPortal_Adjust( 5, 2, 3, 0, pair ), 1 );
	CHECK_EQ( pair[0], 1 );
	CHECK_EQ( pair[1], 2 );
}
COOP_TEST( portal_of_a_door_whose_recess_spans_other_areas ) {
	// first seen standing open, between areas 3 and 4: the portal is the one of its frame, 1 and 2
	int pair[2] = { -1, -1 };
	CoopPortal_Reset();
	CoopPortal_Linked( 5, 1, 2 );
	CoopPortal_Linked( 5, 3, 4 );
	CHECK_EQ( CoopPortal_Adjust( 5, 3, 4, 1, pair ), 1 );
	CHECK_EQ( pair[0], 1 );
	CHECK_EQ( pair[1], 2 );
}
COOP_TEST( portal_forgotten_by_the_next_map ) {
	int pair[2] = { -1, -1 };
	CoopPortal_Reset();
	CHECK_EQ( CoopPortal_Adjust( 5, 1, 2, 1, pair ), 1 );
	CoopPortal_Reset();
	CHECK_EQ( CoopPortal_Adjust( 5, -1, -1, 0, pair ), 0 );	// what it opened there is forgotten
	CHECK_EQ( CoopPortal_Adjust( 5, 3, 4, 1, pair ), 1 );	// and so is where
	CHECK_EQ( pair[0], 3 );
}
COOP_TEST( portal_counts_several_opens ) {
	int pair[2] = { -1, -1 };
	CoopPortal_Reset();
	CHECK_EQ( CoopPortal_Adjust( 5, 1, 2, 1, pair ), 1 );
	CHECK_EQ( CoopPortal_Adjust( 5, 1, 2, 1, pair ), 1 );
	CHECK_EQ( CoopPortal_Adjust( 5, 1, 2, 0, pair ), 1 );
	CHECK_EQ( CoopPortal_Adjust( 5, 1, 2, 0, pair ), 1 );
	CHECK_EQ( CoopPortal_Adjust( 5, 1, 2, 0, pair ), 0 );
}
COOP_TEST( portal_bad_entity_numbers ) {
	int pair[2] = { -1, -1 };
	CoopPortal_Reset();
	CoopPortal_Linked( -1, 1, 2 );
	CHECK_EQ( CoopPortal_Adjust( COOP_PORTAL_ENTS, 1, 2, 1, pair ), 0 );
	CHECK_EQ( CoopPortal_Adjust( -1, 1, 2, 1, pair ), 0 );
}
