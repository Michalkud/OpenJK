#include "coop_test.h"
#include "coop_feed.h"

COOP_TEST( feed_hands_out_in_chunks_with_offsets ) {
	coopFeed_t f;
	CoopFeed_Add( &f, "abcdefghij\n", 1000 );
	long long off = -1;
	std::string c;
	CHECK_EQ( CoopFeed_Take( &f, 4, &off, &c ), 4 );
	CHECK_EQ( off, 0 );
	CHECK( c == "abcd" );
	CHECK_EQ( CoopFeed_Take( &f, 100, &off, &c ), 7 );
	CHECK_EQ( off, 4 );
	CHECK( c == "efghij\n" );
	CHECK_EQ( CoopFeed_Take( &f, 100, &off, &c ), 0 );
}

COOP_TEST( feed_ack_frees_and_rewind_sends_again ) {
	coopFeed_t f;
	CoopFeed_Add( &f, "one\ntwo\n", 1000 );
	long long off;
	std::string c;
	CoopFeed_Take( &f, 4, &off, &c );
	CoopFeed_Take( &f, 4, &off, &c );
	CoopFeed_Ack( &f, 4 );			// the first chunk arrived, the second is on its way
	CHECK_EQ( (int)f.buf.size(), 4 );
	CoopFeed_Rewind( &f );			// the link broke
	CHECK_EQ( CoopFeed_Take( &f, 100, &off, &c ), 4 );
	CHECK_EQ( off, 4 );				// only what the host never confirmed
	CHECK( c == "two\n" );
	CoopFeed_Ack( &f, 1000 );		// never more than was handed out
	CHECK_EQ( f.base, 8 );
}

COOP_TEST( feed_full_buffer_drops_the_oldest_whole_lines ) {
	coopFeed_t f;
	for ( int i = 0; i < 20; i++ ) {
		CoopFeed_Add( &f, "0123456789\n", 100 );		// 11 bytes a line
	}
	CHECK( f.buf.size() <= 100 );
	CHECK( f.dropped > 0 );
	CHECK( f.buf.size() > 0 && f.buf[f.buf.size() - 1] == '\n' );
	CHECK( f.buf.compare( 0, 11, "0123456789\n" ) == 0 );		// it starts at a line
	CHECK_EQ( f.base, f.dropped );
	long long off;
	std::string c;
	CHECK_EQ( CoopFeed_Take( &f, 1000, &off, &c ), (int)f.buf.size() );
	CHECK_EQ( off, f.base );
}

COOP_TEST( feed_clear_forgets_everything ) {
	coopFeed_t f;
	CoopFeed_Add( &f, "secret\n", 100 );
	CoopFeed_Clear( &f );
	long long off;
	std::string c;
	CHECK_EQ( CoopFeed_Take( &f, 100, &off, &c ), 0 );
	CoopFeed_Add( &f, "later\n", 100 );
	CHECK_EQ( CoopFeed_Take( &f, 100, &off, &c ), 6 );
	CHECK_EQ( off, 7 );			// offsets go on: the host sees the cleared text as a gap, not as a repeat
}

COOP_TEST( feed_host_stores_each_byte_once ) {
	coopFeedRx_t rx;
	int skip;
	long long gap;
	CHECK_EQ( CoopFeedRx_Accept( &rx, 0, 10, &skip, &gap ), 1 );
	CHECK_EQ( skip, 0 );
	CHECK_EQ( gap, 0 );
	CHECK_EQ( CoopFeedRx_Accept( &rx, 0, 10, &skip, &gap ), 0 );		// the same chunk again
	CHECK_EQ( CoopFeedRx_Accept( &rx, 5, 10, &skip, &gap ), 1 );		// a resend that reaches further
	CHECK_EQ( skip, 5 );
	CHECK_EQ( rx.have, 15 );
	CHECK_EQ( CoopFeedRx_Accept( &rx, 100, 10, &skip, &gap ), 1 );		// the guest dropped lines in between
	CHECK_EQ( gap, 85 );
	CHECK_EQ( skip, 0 );
	CHECK_EQ( CoopFeedRx_Accept( &rx, 110, 0, &skip, &gap ), 0 );
	CHECK_EQ( CoopFeedRx_Accept( &rx, -5, 10, &skip, &gap ), 0 );
}

COOP_TEST( feed_safe_names ) {
	CHECK( CoopFeed_SafeName( "20261214-153000" ) );
	CHECK( !CoopFeed_SafeName( "" ) );
	CHECK( !CoopFeed_SafeName( "../x" ) );
	CHECK( !CoopFeed_SafeName( "a b" ) );
	CHECK( !CoopFeed_SafeName( "a/b" ) );
}

COOP_TEST( feed_stamps_every_line_once ) {
	std::string out;
	bool start = true;
	CoopFeed_StampLines( "12:30:05", "COOP: one\ntwo", &start, &out );
	CHECK( out == "[12:30:05] COOP: one\n[12:30:05] two" );
	CHECK( !start );
	out.clear();
	CoopFeed_StampLines( "12:30:06", " more\n", &start, &out );		// the rest of the same line: no new stamp
	CHECK( out == " more\n" );
	CHECK( start );
}
