#include "coop_test.h"
#include "coop_surf.h"

COOP_TEST( surf_pack_keeps_the_surface_and_both_flags ) {
	const int off = CoopSurf_Pack( 37, COOPSURF_FLAG_OFF );
	CHECK( CoopSurf_Valid( off ) );
	CHECK_EQ( CoopSurf_Surface( off ), 37 );
	CHECK_EQ( CoopSurf_Flags( off ), COOPSURF_FLAG_OFF );
	const int nodesc = CoopSurf_Pack( 0, COOPSURF_FLAG_NODESCENDANTS );
	CHECK_EQ( CoopSurf_Surface( nodesc ), 0 );
	CHECK_EQ( CoopSurf_Flags( nodesc ), COOPSURF_FLAG_NODESCENDANTS );
	const int both = CoopSurf_Pack( 9999, COOPSURF_FLAG_OFF | COOPSURF_FLAG_NODESCENDANTS );
	CHECK_EQ( CoopSurf_Surface( both ), 9999 );
	CHECK_EQ( CoopSurf_Flags( both ), COOPSURF_FLAG_OFF | COOPSURF_FLAG_NODESCENDANTS );
}

COOP_TEST( surf_an_override_that_shows_the_surface_is_kept_as_flags_0 ) {
	// Galak turns "torso_galakface_off" ON (flags 0) over the model's default of off: that has to arrive too
	const int on = CoopSurf_Pack( 12, 0 );
	CHECK( CoopSurf_Valid( on ) );
	CHECK_EQ( CoopSurf_Surface( on ), 12 );
	CHECK_EQ( CoopSurf_Flags( on ), 0 );
}

COOP_TEST( surf_other_flag_bits_of_the_model_do_not_travel ) {
	const int p = CoopSurf_Pack( 5, 0x1 | 0x4 | COOPSURF_FLAG_OFF );		// isbolt, a spare bit, off
	CHECK_EQ( CoopSurf_Flags( p ), COOPSURF_FLAG_OFF );
}

COOP_TEST( surf_generated_and_bolt_entries_are_no_model_surface ) {
	CHECK( CoopSurf_Pack( 3, COOPSURF_FLAG_GENERATED ) < 0 );
	CHECK( CoopSurf_Pack( 10000, 0 ) < 0 );
	CHECK( CoopSurf_Pack( -1, COOPSURF_FLAG_OFF ) < 0 );
}

COOP_TEST( surf_a_foreign_value_is_not_valid ) {
	CHECK( !CoopSurf_Valid( -1 ) );
	CHECK( !CoopSurf_Valid( 10000 << 2 ) );
	CHECK( CoopSurf_Valid( 0 ) );
}

COOP_TEST( surf_add_skips_what_is_no_surface_and_drops_what_does_not_fit ) {
	int list[3];
	int n = 0;
	n = CoopSurf_Add( list, n, 3, 4, COOPSURF_FLAG_OFF );
	n = CoopSurf_Add( list, n, 3, -1, 0 );
	n = CoopSurf_Add( list, n, 3, 7, COOPSURF_FLAG_GENERATED );
	CHECK_EQ( n, 1 );
	n = CoopSurf_Add( list, n, 3, 8, 0 );
	n = CoopSurf_Add( list, n, 3, 9, COOPSURF_FLAG_NODESCENDANTS );
	n = CoopSurf_Add( list, n, 3, 10, 0 );		// full
	CHECK_EQ( n, 3 );
	CHECK_EQ( CoopSurf_Surface( list[0] ), 4 );
	CHECK_EQ( CoopSurf_Surface( list[1] ), 8 );
	CHECK_EQ( CoopSurf_Surface( list[2] ), 9 );
	CHECK_EQ( CoopSurf_Flags( list[2] ), COOPSURF_FLAG_NODESCENDANTS );
}
