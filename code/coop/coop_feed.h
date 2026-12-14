#pragma once
// coop: the guest's tracking records go to the host (issue #14). Pure module (unit tested): the guest keeps what it
// wants the host to have in a bounded buffer and hands it out in chunks, each with its absolute offset; the host
// stores a chunk only once, so a resend after the link broke does not repeat lines. coop_feed.cpp carries them
// as "trkpart" reliable commands.
#include <string>

struct coopFeed_t {
	std::string		buf;			// bytes from `base` on: what the host has not confirmed
	long long		base;			// absolute offset of buf[0]
	long long		sent;			// absolute offset up to which chunks were handed out (confirmed or on their way)
	long long		dropped;		// bytes thrown away because the buffer was full
	coopFeed_t() : base( 0 ), sent( 0 ), dropped( 0 ) {}
};

// append text; when more than cap bytes wait, the oldest whole lines go (the newest text is what matters)
void CoopFeed_Add( coopFeed_t *f, const char *text, size_t cap );
// the next unsent bytes (at most maxChunk) with their offset; returns their length, 0 when nothing waits
int CoopFeed_Take( coopFeed_t *f, int maxChunk, long long *offset, std::string *chunk );
// the host confirmed everything before upTo
void CoopFeed_Ack( coopFeed_t *f, long long upTo );
// the link broke: what was handed out and not confirmed goes again
void CoopFeed_Rewind( coopFeed_t *f );
// tracking was switched off: nothing is kept, nothing is sent
void CoopFeed_Clear( coopFeed_t *f );

// host: one stream from one guest
struct coopFeedRx_t {
	long long		have;			// bytes stored so far (absolute offset of the next one)
	coopFeedRx_t() : have( 0 ) {}
};
// a chunk of len bytes at offset off: how many of its first bytes are already stored (*skip), how many bytes came
// before it that never arrived (*gap, the guest's buffer overflowed). Returns 0 for a chunk wholly stored already.
int CoopFeedRx_Accept( coopFeedRx_t *rx, long long off, int len, int *skip, long long *gap );

// "20261214-153000" style ids and the safe part of a file name: letters, digits and dashes only
bool CoopFeed_SafeName( const char *s );
// a console line the guest sends gets its own clock in front of it: "[12:30:05] text"; atLineStart tracks whether the
// text so far ended with a newline
void CoopFeed_StampLines( const char *clock, const char *text, bool *atLineStart, std::string *out );
