#include "coop_path.h"
#include <math.h>
#include <string.h>
#include <algorithm>
#include <vector>

static float CoopPath_Dist( const float a[3], const float b[3] ) {
	const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
	return sqrtf( dx * dx + dy * dy + dz * dz );
}

namespace {
struct OpenItem {
	float	f;
	int		node;
	bool operator<( const OpenItem &o ) const { return f > o.f; }	// std::priority_queue order: smallest f first
};
}

int CoopPath_Find( const coopPathGraph_t *g, const coopPathEnd_t *starts, int numStarts,
		const coopPathEnd_t *goals, int numGoals, int maxExpand, int *out, int maxOut, float *total, int *expanded ) {
	if ( expanded ) {
		*expanded = 0;
	}
	if ( total ) {
		*total = 0.0f;
	}
	const int n = g->numNodes;
	if ( n <= 0 || numStarts <= 0 || numGoals <= 0 || maxOut <= 0 ) {
		return 0;
	}
	// node n (one past the waypoints) is the partner: the goals link to it with their exit cost
	const int sink = n;
	std::vector<float> best( n + 1, -1.0f );		// -1: not reached
	std::vector<float> exitCost( n, -1.0f );
	std::vector<int> from( n + 1, -1 );
	std::vector<char> closed( n + 1, 0 );
	for ( int i = 0; i < numGoals; i++ ) {
		const int k = goals[i].node;
		if ( k >= 0 && k < n && ( exitCost[k] < 0.0f || goals[i].cost < exitCost[k] ) ) {
			exitCost[k] = goals[i].cost < 0.0f ? 0.0f : goals[i].cost;
		}
	}
	// h: the straight distance to the nearest goal plus its exit (never more than the rest of the way: admissible
	// and consistent, the triangle inequality holds for each goal)
	std::vector<int> goalNodes;
	for ( int k = 0; k < n; k++ ) {
		if ( exitCost[k] >= 0.0f ) {
			goalNodes.push_back( k );
		}
	}
	if ( goalNodes.empty() ) {
		return 0;
	}
	auto h = [&]( int node ) -> float {
		if ( node == sink ) {
			return 0.0f;
		}
		float m = 1e30f;
		for ( size_t i = 0; i < goalNodes.size(); i++ ) {
			const float d = CoopPath_Dist( g->pos[node], g->pos[goalNodes[i]] ) + exitCost[goalNodes[i]];
			if ( d < m ) {
				m = d;
			}
		}
		return m;
	};
	std::vector<OpenItem> open;
	for ( int i = 0; i < numStarts; i++ ) {
		const int k = starts[i].node;
		const float c = starts[i].cost < 0.0f ? 0.0f : starts[i].cost;
		if ( k >= 0 && k < n && ( best[k] < 0.0f || c < best[k] ) ) {
			best[k] = c;
			from[k] = -1;
			open.push_back( { c + h( k ), k } );
			std::push_heap( open.begin(), open.end() );
		}
	}
	int pops = 0;
	while ( !open.empty() ) {
		std::pop_heap( open.begin(), open.end() );
		const OpenItem item = open.back();
		open.pop_back();
		const int cur = item.node;
		if ( closed[cur] ) {
			continue;
		}
		closed[cur] = 1;
		if ( cur == sink ) {
			break;
		}
		if ( ++pops > maxExpand ) {
			break;
		}
		const float gCur = best[cur];
		if ( exitCost[cur] >= 0.0f ) {
			const float c = gCur + exitCost[cur];
			if ( best[sink] < 0.0f || c < best[sink] ) {
				best[sink] = c;
				from[sink] = cur;
				open.push_back( { c, sink } );
				std::push_heap( open.begin(), open.end() );
			}
		}
		for ( int e = g->first[cur]; e < g->first[cur + 1]; e++ ) {
			const int next = g->to[e];
			if ( next < 0 || next >= n || closed[next] ) {
				continue;
			}
			float c = g->cost ? g->cost[e] : CoopPath_Dist( g->pos[cur], g->pos[next] );
			if ( c < 0.0f ) {
				continue;		// a link that is not walked
			}
			c += gCur;
			if ( best[next] < 0.0f || c < best[next] ) {
				best[next] = c;
				from[next] = cur;
				open.push_back( { c + h( next ), next } );
				std::push_heap( open.begin(), open.end() );
			}
		}
	}
	if ( expanded ) {
		*expanded = pops;
	}
	if ( best[sink] < 0.0f ) {
		return 0;		// (out of pops with the partner reached: the best way found so far)
	}
	int count = 0;
	for ( int k = from[sink]; k >= 0; k = from[k] ) {
		if ( ++count > maxOut ) {
			return 0;
		}
	}
	int i = count;
	for ( int k = from[sink]; k >= 0; k = from[k] ) {
		out[--i] = k;
	}
	if ( total ) {
		*total = best[sink];
	}
	return count;
}

int CoopPath_Pull( float ( *pts )[3], int n, const int *keep, int lookahead, coopPathClear_t clear, void *ctx ) {
	if ( n <= 2 || !clear ) {
		return n;
	}
	if ( lookahead < 2 ) {
		return n;
	}
	std::vector<int> kept;
	kept.push_back( 0 );
	int at = 0;
	while ( at < n - 1 ) {
		int next = at + 1;
		// the farthest point within reach (no kept point skipped): one straight walk from at
		int limit = at + lookahead < n - 1 ? at + lookahead : n - 1;
		for ( int j = at + 2; j <= limit; j++ ) {
			if ( keep && keep[j - 1] ) {
				limit = j - 1;
				break;
			}
		}
		for ( int j = limit; j >= at + 2; j-- ) {
			if ( clear( ctx, pts[at], pts[j] ) ) {
				next = j;
				break;
			}
		}
		kept.push_back( next );
		at = next;
	}
	for ( size_t i = 0; i < kept.size(); i++ ) {
		if ( (int)i != kept[i] ) {
			memcpy( pts[i], pts[kept[i]], sizeof( pts[i] ) );
		}
	}
	return (int)kept.size();
}

float CoopPath_Length( const float ( *pts )[3], int n ) {
	float len = 0.0f;
	for ( int i = 1; i < n; i++ ) {
		len += CoopPath_Dist( pts[i - 1], pts[i] );
	}
	return len;
}

void CoopPath_At( const float ( *pts )[3], int n, float s, float out[3], float dir[3] ) {
	dir[0] = 1.0f;
	dir[1] = dir[2] = 0.0f;
	if ( n <= 0 ) {
		out[0] = out[1] = out[2] = 0.0f;
		return;
	}
	memcpy( out, pts[0], sizeof( float ) * 3 );
	if ( n == 1 ) {
		return;
	}
	for ( int i = 1; i < n; i++ ) {
		const float len = CoopPath_Dist( pts[i - 1], pts[i] );
		if ( len <= 0.0f ) {
			continue;
		}
		for ( int k = 0; k < 3; k++ ) {
			dir[k] = ( pts[i][k] - pts[i - 1][k] ) / len;
		}
		if ( s <= len || i == n - 1 ) {
			const float t = s < 0.0f ? 0.0f : s > len ? len : s;
			for ( int k = 0; k < 3; k++ ) {
				out[k] = pts[i - 1][k] + dir[k] * t;
			}
			return;
		}
		s -= len;
	}
	memcpy( out, pts[n - 1], sizeof( float ) * 3 );
}

int CoopPath_Dashes( const float ( *pts )[3], int n, float from, float to, float dash, float gap, float phase,
		float ( *out )[2][3], int maxDashes ) {
	if ( n < 2 || dash <= 0.0f || gap < 0.0f || maxDashes <= 0 ) {
		return 0;
	}
	const float total = CoopPath_Length( pts, n );
	if ( from < 0.0f ) {
		from = 0.0f;
	}
	if ( to > total ) {
		to = total;
	}
	if ( to <= from ) {
		return 0;
	}
	const float period = dash + gap;
	phase = fmodf( phase, period );
	if ( phase < 0.0f ) {
		phase += period;
	}
	// dash k covers [phase + k * period - period, ... + dash]: the first one may start before `from` and be cut
	float s0 = phase - period + floorf( ( from - phase + period ) / period ) * period;
	int count = 0;
	for ( ; s0 < to && count < maxDashes; s0 += period ) {
		float a = s0 > from ? s0 : from;
		float b = s0 + dash < to ? s0 + dash : to;
		if ( b <= a ) {
			continue;
		}
		// the dash's pieces, one per polyline segment it lies on
		float segStart = 0.0f;
		for ( int i = 1; i < n && count < maxDashes; i++ ) {
			const float len = CoopPath_Dist( pts[i - 1], pts[i] );
			const float segEnd = segStart + len;
			const float pa = a > segStart ? a : segStart;
			const float pb = b < segEnd ? b : segEnd;
			if ( len > 0.0f && pb > pa ) {
				for ( int k = 0; k < 3; k++ ) {
					const float d = ( pts[i][k] - pts[i - 1][k] ) / len;
					out[count][0][k] = pts[i - 1][k] + d * ( pa - segStart );
					out[count][1][k] = pts[i - 1][k] + d * ( pb - segStart );
				}
				count++;
			}
			segStart = segEnd;
			if ( segStart >= b ) {
				break;
			}
		}
	}
	return count;
}
