#include "coop_test.h"
#include "coop_version.h"

#include <string.h>

COOP_TEST( version_starts_above_every_number_an_old_build_sent ) {
	CHECK( COOP_PROTOCOL > 10 );	// the October builds sent 1..10 (COOP_PROTOCOL_VERSION)
}

COOP_TEST( version_parse_reads_a_positive_whole_number ) {
	CHECK_EQ( CoopVersion_Parse( "11" ), 11 );
	CHECK_EQ( CoopVersion_Parse( "123" ), 123 );
}

COOP_TEST( version_parse_missing_or_junk_is_zero ) {
	CHECK_EQ( CoopVersion_Parse( NULL ), 0 );
	CHECK_EQ( CoopVersion_Parse( "" ), 0 );			// builds from 850de099 to the check: no argument
	CHECK_EQ( CoopVersion_Parse( "Oct 13 2026 22:22:04" ), 0 );	// an October build's id in the same slot
	CHECK_EQ( CoopVersion_Parse( "-5" ), 0 );
	CHECK_EQ( CoopVersion_Parse( "12x" ), 0 );
	CHECK_EQ( CoopVersion_Parse( "99999999999" ), 0 );
}

COOP_TEST( version_same_numbers_play_together ) {
	CHECK( CoopVersion_Refusal( COOP_PROTOCOL, COOP_PROTOCOL ) == NULL );
}

COOP_TEST( version_guest_without_a_version_is_older ) {
	const char *why = CoopVersion_Refusal( COOP_PROTOCOL, 0 );
	CHECK( why && !strcmp( why, "Hra hosta je starsi nez hra hostitele - aktualizujte obe hry" ) );
}

COOP_TEST( version_host_without_a_version_is_older ) {
	const char *why = CoopVersion_Refusal( 0, COOP_PROTOCOL );
	CHECK( why && !strcmp( why, "Hra hostitele je starsi nez hra hosta - aktualizujte obe hry" ) );
}

COOP_TEST( version_newer_guest_says_the_host_is_older ) {
	const char *why = CoopVersion_Refusal( COOP_PROTOCOL, COOP_PROTOCOL + 1 );
	CHECK( why && strstr( why, "Hra hostitele je starsi" ) );
	why = CoopVersion_Refusal( COOP_PROTOCOL + 1, COOP_PROTOCOL );
	CHECK( why && strstr( why, "Hra hosta je starsi" ) );
}

COOP_TEST( version_reasons_are_one_ascii_line_that_fits_the_wire ) {
	const char *reasons[] = { CoopVersion_Refusal( 2, 1 ), CoopVersion_Refusal( 1, 2 ) };
	for ( const char *why : reasons ) {
		CHECK( why != NULL );
		for ( const char *p = why; *p; p++ ) {
			CHECK( *p >= ' ' && *p < 127 && *p != '"' );	// quoted in an out-of-band line, fonts lack diacritics
		}
	}
}

COOP_TEST( version_safe_arg_keeps_quotes_from_shifting_the_arguments ) {
	char out[64];
	CoopVersion_SafeArg( "Kyle \"the\" Jedi", out, sizeof( out ) );
	CHECK( !strcmp( out, "Kyle 'the' Jedi" ) );
	CoopVersion_SafeArg( "a\nb\tc", out, sizeof( out ) );
	CHECK( !strcmp( out, "a b c" ) );
	CoopVersion_SafeArg( "Padawan", out, sizeof( out ) );
	CHECK( !strcmp( out, "Padawan" ) );
	CoopVersion_SafeArg( NULL, out, sizeof( out ) );
	CHECK( !strcmp( out, "" ) );
	CoopVersion_SafeArg( "abcdef", out, 4 );
	CHECK( !strcmp( out, "abc" ) );
}

COOP_TEST( version_screen_text_breaks_at_the_dash ) {
	char out[128];
	CoopVersion_ScreenText( "Hra hosta je starsi nez hra hostitele - aktualizujte obe hry", out, sizeof( out ) );
	CHECK( !strcmp( out, "Hra hosta je starsi nez hra hostitele\naktualizujte obe hry" ) );
	CoopVersion_ScreenText( "spatne heslo", out, sizeof( out ) );
	CHECK( !strcmp( out, "spatne heslo" ) );
	CoopVersion_ScreenText( "abcdef", out, 4 );
	CHECK( !strcmp( out, "abc" ) );
}
