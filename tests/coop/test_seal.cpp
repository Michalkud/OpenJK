#include "coop_test.h"
#include "coop_seal.h"

#include <cstring>
#include <string>
#include <vector>

// kejim_base (issue #7): trap_field, the red field behind the emplaced gun room's door, and trigger_once "trap"
// (*72) just inside the room; the host stood at the door outside, the guest went on into the room
static const float kFieldMins[3] = { -3584, -2560, -64 }, kFieldMaxs[3] = { -3576, -2496, 64 };
static const float kTrapMins[3] = { -3696, -2624, -64 }, kTrapMaxs[3] = { -3624, -2432, 64 };
static const float kHostAtDoor[3] = { -3527, -2531, -39 };
static const float kGuestInRoom[3] = { -3814, -2499, -39 };
static const float kGuestInTrap[3] = { -3660, -2528, -39 };

static coopSeal_t Field( void ) {
	coopSeal_t s = {};
	memcpy( s.mins, kFieldMins, sizeof( s.mins ) );
	memcpy( s.maxs, kFieldMaxs, sizeof( s.maxs ) );
	CoopSeal_Shape( s.mins, s.maxs, &s.axis );
	s.forward = CoopSeal_Forward( s.mins, s.maxs, s.axis, kGuestInTrap, kTrapMins, kTrapMaxs );
	return s;
}

static coopSealInput_t Held( const coopSeal_t *s, const float first[3], const float partner[3] ) {
	coopSealInput_t in = {};
	in.partnerHere = 1;
	in.waitMs = COOP_SEAL_WAIT_MS;
	memcpy( in.first, first, sizeof( in.first ) );
	memcpy( in.partner, partner, sizeof( in.partner ) );
	in.seals = s;
	in.numSeals = 1;
	return in;
}

COOP_TEST( seal_shape_field_across_a_way ) {
	int axis = -1;
	CHECK( CoopSeal_Shape( kFieldMins, kFieldMaxs, &axis ) );
	CHECK_EQ( axis, 0 );		// thin along x: the way runs east-west
	const float fMins[3] = { -704, -824, -96 }, fMaxs[3] = { -576, -816, 40 };	// kejim_base field2 *159
	CHECK( CoopSeal_Shape( fMins, fMaxs, &axis ) );
	CHECK_EQ( axis, 1 );
	const float bMins[3] = { 7928, -4912, 320 }, bMaxs[3] = { 7976, -4784, 456 };	// cairn_dock1 blockplayer *4
	CHECK( CoopSeal_Shape( bMins, bMaxs, &axis ) );
}
COOP_TEST( seal_shape_not_lights_volumes_debris ) {
	const float lightMins[3] = { -4656, -2696, -32 }, lightMaxs[3] = { -4624, -2688, 0 };		// gunfield's switch light
	CHECK( !CoopSeal_Shape( lightMins, lightMaxs, NULL ) );
	const float pitMins[3] = { 896, -1024, 12928 }, pitMaxs[3] = { 2816, 1024, 13184 };		// a hurt volume over a pit
	CHECK( !CoopSeal_Shape( pitMins, pitMaxs, NULL ) );
	const float chunkMins[3] = { 0, 2936, -668 }, chunkMaxs[3] = { 320, 3080, -564 };		// kejim_post hall debris
	CHECK( !CoopSeal_Shape( chunkMins, chunkMaxs, NULL ) );
	const float lowMins[3] = { 2904, -1064, 104 }, lowMaxs[3] = { 2984, -1040, 152 };		// 48 high: a panel
	CHECK( !CoopSeal_Shape( lowMins, lowMaxs, NULL ) );
}
COOP_TEST( seal_near_the_trigger ) {
	CHECK( CoopSeal_Near( kTrapMins, kTrapMaxs, kFieldMins, kFieldMaxs ) );		// 40 apart
	const float switchMins[3] = { -4664, -2688, -64 }, switchMaxs[3] = { -4616, -2664, 8 };	// gunfield's switch
	CHECK( !CoopSeal_Near( switchMins, switchMaxs, kFieldMins, kFieldMaxs ) );		// 1000 away
}
COOP_TEST( seal_sides_with_clearance ) {
	CHECK_EQ( CoopSeal_Side( kFieldMins, kFieldMaxs, 0, kHostAtDoor ), 1 );
	CHECK_EQ( CoopSeal_Side( kFieldMins, kFieldMaxs, 0, kGuestInRoom ), -1 );
	const float inField[3] = { -3570, -2528, -39 };		// 6 clear of it: a player's box still in it
	CHECK_EQ( CoopSeal_Side( kFieldMins, kFieldMaxs, 0, inField ), 0 );
}
COOP_TEST( seal_forward_from_first_player_or_trigger ) {
	CHECK_EQ( CoopSeal_Forward( kFieldMins, kFieldMaxs, 0, kGuestInTrap, kTrapMins, kTrapMaxs ), -1 );
	const float inField[3] = { -3580, -2528, -39 };
	CHECK_EQ( CoopSeal_Forward( kFieldMins, kFieldMaxs, 0, inField, kTrapMins, kTrapMaxs ), -1 );	// the trigger's side
	const float tMins[3] = { -3600, -2600, -64 }, tMaxs[3] = { -3560, -2450, 64 };	// a trigger over the field
	CHECK_EQ( CoopSeal_Forward( kFieldMins, kFieldMaxs, 0, inField, tMins, tMaxs ), 0 );
}
COOP_TEST( seal_holds_while_partner_outside ) {
	const coopSeal_t s = Field();
	coopSealInput_t in = Held( &s, kGuestInTrap, kHostAtDoor );		// issue #7: guest in the trap, host at the door
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_HOLD );
	CHECK( !CoopSeal_Fires( COOP_SEAL_HOLD ) );
	in.partnerTouched = 1;							// a touch does not count while it stands behind the field
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_HOLD );
}
COOP_TEST( seal_fires_once_both_past ) {
	const coopSeal_t s = Field();
	const float hostInRoom[3] = { -3640, -2540, -39 };
	coopSealInput_t in = Held( &s, kGuestInRoom, hostInRoom );
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_FIRE_PAST );
	const float hostInDoorway[3] = { -3585, -2530, -39 };	// in the field's line: it would be shut in it
	in = Held( &s, kGuestInRoom, hostInDoorway );
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_HOLD );
}
COOP_TEST( seal_first_player_gone_back_holds ) {
	const coopSeal_t s = Field();
	const float hostInRoom[3] = { -3640, -2540, -39 };
	const float guestOutside[3] = { -3450, -2530, -39 };	// went back out for the host
	coopSealInput_t in = Held( &s, guestOutside, hostInRoom );
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_HOLD );
}
COOP_TEST( seal_partner_dead_cutscene_override_fire ) {
	const coopSeal_t s = Field();
	coopSealInput_t in = Held( &s, kGuestInTrap, kHostAtDoor );
	in.partnerHere = 0;
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_FIRE_ALONE );
	in = Held( &s, kGuestInTrap, kHostAtDoor );
	in.cutscene = 1;
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_FIRE_CUTSCENE );
	in = Held( &s, kGuestInTrap, kHostAtDoor );
	in.override = 1;
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_FIRE_OVERRIDE );
}
COOP_TEST( seal_timeout_fires ) {
	const coopSeal_t s = Field();
	coopSealInput_t in = Held( &s, kGuestInTrap, kHostAtDoor );
	in.heldMs = COOP_SEAL_WAIT_MS - 50;
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_HOLD );
	in.heldMs = COOP_SEAL_WAIT_MS;
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_FIRE_TIMEOUT );
	in.waitMs = 0;									// coop_bothCrossWait 0: no limit
	in.heldMs = 10 * COOP_SEAL_WAIT_MS;
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_HOLD );
}
COOP_TEST( seal_unknown_side_needs_partner_touch ) {
	coopSeal_t s = Field();
	s.forward = 0;									// the trigger lay over the field
	const float hostInRoom[3] = { -3640, -2540, -39 };
	coopSealInput_t in = Held( &s, kGuestInRoom, hostInRoom );
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_HOLD );
	in.partnerTouched = 1;
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_FIRE_PAST );
}
COOP_TEST( seal_every_blocker_counts ) {
	coopSeal_t s[2] = { Field(), Field() };
	const float bMins[3] = { -704, -824, -96 }, bMaxs[3] = { -576, -816, 40 };
	memcpy( s[1].mins, bMins, sizeof( bMins ) );
	memcpy( s[1].maxs, bMaxs, sizeof( bMaxs ) );
	CoopSeal_Shape( bMins, bMaxs, &s[1].axis );
	s[1].forward = 1;								// players must be north of y -800 too
	const float hostInRoom[3] = { -3640, -2540, -39 };
	coopSealInput_t in = Held( s, kGuestInRoom, hostInRoom );
	in.numSeals = 2;
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_HOLD );
	s[1].forward = -1;
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_FIRE_PAST );
}
COOP_TEST( seal_hint_every_few_seconds ) {
	CHECK( CoopSeal_HintDue( 1000, -1 ) );
	CHECK( !CoopSeal_HintDue( 1000 + COOP_SEAL_HINT_MS - 1, 1000 ) );
	CHECK( CoopSeal_HintDue( 1000 + COOP_SEAL_HINT_MS, 1000 ) );
}
COOP_TEST( seal_words_never_null ) {
	for ( int v = COOP_SEAL_HOLD; v <= COOP_SEAL_FIRE_OVERRIDE; v++ ) {
		CHECK( CoopSeal_Words( (coopSealVerdict_t)v ) != NULL );
		CHECK_EQ( CoopSeal_Fires( (coopSealVerdict_t)v ), v != COOP_SEAL_HOLD );
	}
}

// ---------------------------------------------------------------- IBI scripts

static void PutInt( std::string &b, int v ) {
	for ( int i = 0; i < 4; i++ ) {
		b += (char)( ( v >> ( 8 * i ) ) & 0xff );
	}
}
static void Block( std::string &b, int id, const std::vector<std::string> &texts ) {
	PutInt( b, id );
	PutInt( b, (int)texts.size() );
	b += (char)0;
	for ( const std::string &t : texts ) {
		PutInt( b, 1 );		// TK_STRING
		PutInt( b, (int)t.size() + 1 );
		b += t;
		b += (char)0;
	}
}
static std::string Header( void ) {
	std::string b( "IBI\0", 4 );
	PutInt( b, 0x3f8ccccd );	// version 1.1
	return b;
}
struct Seen { std::vector<std::pair<int, std::string>> names; };
static void Note( void *ctx, int command, const char *name ) {
	( (Seen *)ctx )->names.push_back( { command, name } );
}

COOP_TEST( seal_script_uses_and_runs ) {
	std::string b = Header();						// kejim_base/trap, shortened
	Block( b, COOP_SEAL_IBI_USE, { "trap_field" } );
	Block( b, 23, {} );								// a wait
	Block( b, COOP_SEAL_IBI_USE, { "trap_enemy1" } );
	Block( b, COOP_SEAL_IBI_RUN, { "kejim_base/more" } );
	Block( b, 20, { "CHAN_AUTO", "sound/movers/switches/switch2.wav" } );	// a sound: not a name
	Seen seen;
	int camera = -1;
	CHECK_EQ( CoopSeal_ScanScript( (const unsigned char *)b.data(), (int)b.size(), &camera, Note, &seen ), 1 );
	CHECK_EQ( camera, 0 );
	CHECK_EQ( seen.names.size(), 3 );
	if ( seen.names.size() == 3 ) {
		CHECK( seen.names[0].first == COOP_SEAL_IBI_USE && seen.names[0].second == "trap_field" );
		CHECK( seen.names[1].second == "trap_enemy1" );
		CHECK( seen.names[2].first == COOP_SEAL_IBI_RUN && seen.names[2].second == "kejim_base/more" );
	}
}
COOP_TEST( seal_script_camera_is_a_cutscene ) {
	std::string b = Header();
	Block( b, COOP_SEAL_IBI_CAMERA, {} );
	Block( b, COOP_SEAL_IBI_USE, { "hall_floor1" } );
	int camera = 0;
	CHECK_EQ( CoopSeal_ScanScript( (const unsigned char *)b.data(), (int)b.size(), &camera, NULL, NULL ), 1 );
	CHECK_EQ( camera, 1 );
}
COOP_TEST( seal_script_broken_data ) {
	CHECK_EQ( CoopSeal_ScanScript( NULL, 0, NULL, NULL, NULL ), 0 );
	CHECK_EQ( CoopSeal_ScanScript( (const unsigned char *)"NOTIBI00", 8, NULL, NULL, NULL ), 0 );
	std::string b = Header();
	Block( b, COOP_SEAL_IBI_USE, { "trap_field" } );
	Seen seen;
	CHECK_EQ( CoopSeal_ScanScript( (const unsigned char *)b.data(), (int)b.size() - 3, NULL, Note, &seen ), 0 );
	CHECK_EQ( seen.names.size(), 0 );				// the cut value is never read
	std::string bad = Header();
	PutInt( bad, COOP_SEAL_IBI_USE );
	PutInt( bad, 1 );
	bad += (char)0;
	PutInt( bad, 1 );
	PutInt( bad, 1 << 30 );							// a size past the end
	CHECK_EQ( CoopSeal_ScanScript( (const unsigned char *)bad.data(), (int)bad.size(), NULL, Note, &seen ), 0 );
	std::string empty = Header();
	CHECK_EQ( CoopSeal_ScanScript( (const unsigned char *)empty.data(), (int)empty.size(), NULL, Note, &seen ), 1 );
}
COOP_TEST( seal_gunfield_switch_holds_until_partner_in ) {
	// the gun room's switch (*85) toggles trap_field; the guest is at it, the host still outside the field
	const float guestAtSwitch[3] = { -4640, -2650, -39 };
	coopSeal_t s = {};
	memcpy( s.mins, kFieldMins, sizeof( s.mins ) );
	memcpy( s.maxs, kFieldMaxs, sizeof( s.maxs ) );
	CHECK( CoopSeal_Shape( s.mins, s.maxs, &s.axis ) );
	const float swMins[3] = { -4664, -2688, -64 }, swMaxs[3] = { -4616, -2664, 8 };
	s.forward = CoopSeal_Forward( s.mins, s.maxs, s.axis, guestAtSwitch, swMins, swMaxs );
	CHECK_EQ( s.forward, -1 );
	coopSealInput_t in = Held( &s, guestAtSwitch, kHostAtDoor );
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_HOLD );
	const float hostInRoom[3] = { -3814, -2499, -39 };
	in = Held( &s, guestAtSwitch, hostInRoom );
	CHECK_EQ( CoopSeal_Decide( &in ), COOP_SEAL_FIRE_PAST );
}
COOP_TEST( seal_listed_traps ) {
	CHECK_EQ( CoopSeal_Listed( "kejim_base", "trap" ), 1 );
	CHECK_EQ( CoopSeal_Listed( "KEJIM_BASE", "Trap" ), 1 );
	CHECK_EQ( CoopSeal_Listed( "kejim_base", "gunfield" ), 2 );		// the gun room's switch: toggles trap_field from afar
	CHECK_EQ( CoopSeal_Listed( "kejim_base", "gun_fields" ), 0 );
	CHECK_EQ( CoopSeal_Listed( NULL, "trap" ), 0 );
}
