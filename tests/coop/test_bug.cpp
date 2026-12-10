#include "coop_test.h"
#include "coop_bug.h"

#include <string.h>

static coopBugRx_t rx;

COOP_TEST( bug_tail_keeps_the_newest_whole_lines ) {
	static coopTail_t t;
	char line[40];
	for ( int i = 0; i < 5000; i++ ) {
		snprintf( line, sizeof( line ), "line %d\n", i );
		CoopTail_Add( &t, line );
	}
	CHECK( !strncmp( t.text, "line ", 5 ) );
	CHECK( strstr( t.text, "line 4999\n" ) != NULL );
	CHECK( strstr( t.text, "line 100\n" ) == NULL );
	CHECK_EQ( (int)strlen( t.text ), t.len );
	CHECK( t.len < (int)sizeof( t.text ) );
}

COOP_TEST( bug_tail_survives_a_text_longer_than_itself ) {
	static coopTail_t t;
	static char big[40000];
	memset( big, 'x', sizeof( big ) - 1 );
	CoopTail_Add( &t, "a\n" );
	CoopTail_Add( &t, big );
	CHECK_EQ( (int)strlen( t.text ), t.len );
	CHECK( t.len < (int)sizeof( t.text ) );
}

COOP_TEST( bug_id_names_only_a_folder ) {
	CHECK( CoopBug_SafeId( "20261210-131500-guest" ) );
	CHECK( !CoopBug_SafeId( "" ) );
	CHECK( !CoopBug_SafeId( "../x" ) );
	CHECK( !CoopBug_SafeId( "a/b" ) );
	CHECK( CoopBug_SafeId( "1234567890123456789012345678901234567890" ) );
	CHECK( !CoopBug_SafeId( "12345678901234567890123456789012345678901" ) );
}

COOP_TEST( bug_guest_id_is_only_a_guests ) {
	CHECK( CoopBug_GuestId( "20261210-131500-guest" ) );
	CHECK( !CoopBug_GuestId( "20261210-131500-host" ) );
	CHECK( !CoopBug_GuestId( "20261210-131500-guest2" ) );
	CHECK( !CoopBug_GuestId( "20261210-131500-gues" ) );
	CHECK( !CoopBug_GuestId( "2026121x-131500-guest" ) );
	CHECK( !CoopBug_GuestId( "" ) );
}

COOP_TEST( bug_json_escapes_what_a_player_types ) {
	char out[64];
	CoopBug_Json( "a\"b\\\n\xe1", out, sizeof( out ) );
	CHECK( !strcmp( out, "a\\\"b\\\\\\u000a\\u00e1" ) );
	char small[10];
	CHECK( CoopBug_Json( "\n\n\n\n", small, sizeof( small ) ) == 6 );		// never half an escape
}

COOP_TEST( bug_part_arrives_in_pieces ) {
	char hex[9];
	CoopBug_Hex( (const unsigned char *)"ab\xff\x00", 4, hex );
	CHECK( !strcmp( hex, "6162ff00" ) );
	CHECK_EQ( CoopBugRx_Part( &rx, "r-1", 0, 6, 0, hex ), 1 );
	CHECK_EQ( CoopBugRx_Part( &rx, "r-1", 0, 6, 4, "6364" ), 2 );
	CHECK( !memcmp( rx.data, "ab\xff\x00" "cd", 6 ) );
}

COOP_TEST( bug_part_starts_again_after_the_link_broke ) {
	CHECK_EQ( CoopBugRx_Part( &rx, "r-2", 1, 4, 0, "6161" ), 1 );
	CHECK_EQ( CoopBugRx_Part( &rx, "r-2", 1, 4, 0, "6262" ), 1 );
	CHECK_EQ( CoopBugRx_Part( &rx, "r-2", 1, 4, 2, "6363" ), 2 );
	CHECK( !memcmp( rx.data, "bbcc", 4 ) );
}

COOP_TEST( bug_part_refuses_what_does_not_fit ) {
	CHECK_EQ( CoopBugRx_Part( &rx, "../r", 0, 4, 0, "6161" ), 0 );
	CHECK_EQ( CoopBugRx_Part( &rx, "r-3", 4, 4, 0, "6161" ), 0 );
	CHECK_EQ( CoopBugRx_Part( &rx, "r-3", -1, 4, 0, "6161" ), 0 );
	CHECK_EQ( CoopBugRx_Part( &rx, "r-3", 0, COOP_BUG_MAX_PART + 1, 0, "6161" ), 0 );
	CHECK_EQ( CoopBugRx_Part( &rx, "r-3", 0, 4, 0, "616" ), 0 );
	CHECK_EQ( CoopBugRx_Part( &rx, "r-3", 0, 4, 0, "61zz" ), 0 );
	CHECK_EQ( CoopBugRx_Part( &rx, "r-3", 0, 4, 0, "6161616161" ), 0 );
	CHECK_EQ( CoopBugRx_Part( &rx, "r-3", 0, 4, 2147483647, "6161" ), 0 );
	CHECK_EQ( CoopBugRx_Part( &rx, "r-3", 0, 4, 0, "6161" ), 1 );
	CHECK_EQ( CoopBugRx_Part( &rx, "r-3", 0, 4, 3, "61" ), 0 );		// a hole
	CHECK_EQ( CoopBugRx_Part( &rx, "r-4", 0, 4, 2, "6161" ), 0 );	// another report's middle
}
