#include "coop_test.h"
#include "coop_leave.h"

#include <string.h>

// yavin_final: the credits end, the menu sets sv_killserver and SV_Frame runs SV_Shutdown( "Server was killed.\n" )
// (run 20261209-121207-87649: the guest was never told and stood still)
COOP_TEST( leave_end_of_game_closes_the_link_as_game_finished ) {
	const char *reason = CoopLeave_Reason( "Server was killed.\n", 1 );
	CHECK( reason && !strcmp( reason, "game finished" ) );
}

COOP_TEST( leave_host_menu_or_disconnect_closes_the_link ) {
	const char *killed = CoopLeave_Reason( "Server was killed.\n", 0 );
	const char *disconnected = CoopLeave_Reason( "Server disconnected", 0 );	// "Leave" / disconnect: ERR_DISCONNECT
	CHECK( killed && !strcmp( killed, "host left the game" ) );
	CHECK( disconnected && !strcmp( disconnected, "host left the game" ) );
}

COOP_TEST( leave_quit_is_left_to_coop_shutdown ) {
	CHECK( CoopLeave_Reason( "Server quit\n", 0 ) == NULL );
	CHECK( CoopLeave_Reason( "Server quit\n", 1 ) == NULL );	// a quit during the credits still says "quit"
}

COOP_TEST( leave_engine_fault_says_so ) {
	const char *reason = CoopLeave_Reason( "Server crashed: bad thing\n", 0 );
	CHECK( reason && !strcmp( reason, "host game stopped by an engine fault" ) );
	reason = CoopLeave_Reason( "Server fatal crashed: worse\n", 0 );
	CHECK( reason && !strcmp( reason, "host game stopped by an engine fault" ) );
}

COOP_TEST( leave_without_a_message_still_closes ) {
	const char *reason = CoopLeave_Reason( NULL, 0 );
	CHECK( reason && !strcmp( reason, "host left the game" ) );
}
