// The jump simulator. See coop_jumpsim.h; the rules are docs/coop/jump-physics.md 2 (line numbers there are the game's).
#include "coop_jumpsim.h"
#include <math.h>
#include <string.h>

#define OVERCLIP			1.001f
#define STEPSIZE			18.0f
#define MIN_WALK_NORMAL		0.7f
#define JUMP_VELOCITY		225.0f
#define RUN_SPEED			250.0f
#define MAX_CLIP_PLANES		5

static const float kStrength[4] = { 225, 420, 590, 840 };	// forceJumpStrength
static const float kHeight[4] = { 32, 96, 192, 384 };		// forceJumpHeight
const float coopJumpRise[4] = { 31.6f, 95.2f, 190.5f, 383.4f };
const float coopJumpReach[4] = { 142, 242, 394, 642 };

void CoopJumpSim_DefaultWorld( coopSimWorld_t *w ) {
	memset( w, 0, sizeof( *w ) );
	w->gravity = 800;
	w->mins[0] = w->mins[1] = -15;
	w->maxs[0] = w->maxs[1] = 15;
	w->mins[2] = -24;
	w->maxs[2] = 40;
	w->stepMs = 8;
	w->decideMs = 50;
}

int CoopJumpSim_Stick( float speed ) {
	const int f = (int)floorf( 127.0f * speed / RUN_SPEED + 0.5f );
	return f < 0 ? 0 : f > 127 ? 127 : f;
}

float CoopJumpSim_SpeedAfter( float runup, float stepMs ) {
	const float dt = stepMs / 1000.0f;
	float v = 0, d = 0;
	while ( d < runup && v < RUN_SPEED - 0.01f ) {
		v -= ( v > 100 ? v : 100 ) * 6 * dt;
		v = v < 0 ? 0 : v;
		v = v + 12 * dt * RUN_SPEED > RUN_SPEED ? RUN_SPEED : v + 12 * dt * RUN_SPEED;
		d += v * dt;
	}
	return v;
}

// ---------------------------------------------------------------- vectors
static float Dot( const float *a, const float *b ) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void Copy( const float *a, float *o ) { o[0] = a[0]; o[1] = a[1]; o[2] = a[2]; }
static void Ma( const float *a, float s, const float *b, float *o ) { o[0] = a[0] + s * b[0]; o[1] = a[1] + s * b[1]; o[2] = a[2] + s * b[2]; }
static void Scale( const float *a, float s, float *o ) { o[0] = a[0] * s; o[1] = a[1] * s; o[2] = a[2] * s; }
static float Length( const float *a ) { return sqrtf( Dot( a, a ) ); }
static float Normalize( float *a ) {
	const float l = Length( a );
	if ( l > 0 ) {
		Scale( a, 1.0f / l, a );
	}
	return l;
}
static void Normalize2( const float *a, float *o ) {
	Copy( a, o );
	Normalize( o );
}
static void Cross( const float *a, const float *b, float *o ) {
	o[0] = a[1] * b[2] - a[2] * b[1];
	o[1] = a[2] * b[0] - a[0] * b[2];
	o[2] = a[0] * b[1] - a[1] * b[0];
}
static void Clip( const float *in, const float *n, float *out, float overbounce ) {
	float b = Dot( in, n );
	b = b < 0 ? b * overbounce : b / overbounce;
	Ma( in, -b, n, out );
}

// ---------------------------------------------------------------- one Pmove
struct Sim {
	const coopSimWorld_t	*w;
	coopJumpResult_t		*res;
	int		timeMs;				// of this Pmove
	float	dt;
	float	org[3], vel[3], prevVel[3];
	int		ground, walking, groundPlane;
	float	groundN[3];
	int		jumpHeld, jumping;
	int		fjzSet, jzSet;
	float	fjz, jz;
	int		L, fp, levActive, fjc, levDeb;
	int		pmTime;
	int		f, r, u;
	float	yaw;
	int		hurt, fallDelta;
	int		stuck;

	void Trace( const float *start, const float *end, coopSimTrace_t *tr ) {
		w->trace( w->ctx, start, w->mins, w->maxs, end, timeMs, tr );
		res->traces++;
	}

	int ForceJumpingUp() const {
		return !ground && jumping && vel[2] > 0 && L >= 1 && !( fjc && !levActive );
	}

	void CrashLand() {
		float delta = 0;
		if ( jzSet ) {
			if ( org[2] >= jz ) {
				delta = 0;
			} else {
				const float free = kHeight[L] > 128 ? kHeight[L] : 128;
				delta = ( jz - org[2] - free ) / 2;
				delta = delta < 1 ? 1 : delta;
			}
		}
		if ( delta == 0 ) {
			delta = fabsf( prevVel[2] ) / 10;
		}
		fallDelta = (int)delta;
		hurt = delta >= 50;
	}

	void GroundTrace() {
		float down[3] = { org[0], org[1], org[2] - 0.25f };
		coopSimTrace_t tr;
		Trace( org, down, &tr );
		if ( tr.allSolid ) {
			stuck = 1;
			ground = walking = groundPlane = 0;
			return;
		}
		if ( tr.fraction == 1.0f ) {
			if ( ground ) {
				jz = org[2];			// walked off a ledge: fall damage counts from here
				jzSet = 1;
			}
			ground = walking = groundPlane = 0;
			return;
		}
		if ( vel[2] > 100 && Dot( vel, tr.normal ) > 10 ) {
			ground = walking = groundPlane = 0;		// kicked off
			return;
		}
		if ( tr.normal[2] < MIN_WALK_NORMAL ) {
			ground = walking = 0;
			groundPlane = 1;
			Copy( tr.normal, groundN );
			return;
		}
		walking = groundPlane = 1;
		Copy( tr.normal, groundN );
		if ( !ground ) {
			CrashLand();
			if ( prevVel[2] < -200 ) {
				pmTime = 250;
			}
			if ( f == 0 && r == 0 ) {
				vel[2] = 0;
			}
		}
		ground = 1;
		fjc = 0;
	}

	int CheckJump() {
		if ( ForceJumpingUp() && jumpHeld ) {
			const float cur = org[2] - fjz;
			const float H = kHeight[L];
			if ( ( cur <= 32 || ( fp > 0 && u >= 10 ) ) && cur < H ) {
				if ( cur > 32 && !levActive ) {
					levActive = 1;
				}
				vel[2] = ( H - cur ) / H * kStrength[L] / 10 + 225;
				jumpHeld = 1;
			} else if ( cur > 32 && cur < H - 32 ) {
				vel[2] = vel[2] < 225 ? vel[2] : 225;
			} else {
				vel[2] = 0;
			}
			return 0;
		}
		if ( u < 10 ) {
			return 0;
		}
		if ( jumpHeld ) {
			return 0;
		}
		if ( !ground ) {
			return 0;
		}
		vel[2] = JUMP_VELOCITY;
		fjz = org[2];
		fjzSet = 1;
		jumping = 1;
		jz = org[2];
		jzSet = 1;
		walking = groundPlane = 0;
		jumpHeld = 1;
		ground = 0;
		return 1;
	}

	void Friction() {
		float v[3];
		Copy( vel, v );
		if ( walking ) {
			v[2] = 0;
		}
		const float speed = Length( v );
		if ( speed < 1 ) {
			vel[0] = vel[1] = 0;
			return;
		}
		if ( !walking ) {
			return;				// a dry body in the air
		}
		const float control = speed < 100 ? 100 : speed;
		float ns = speed - control * 6 * dt;
		ns = ns < 0 ? 0 : ns;
		Scale( vel, ns / speed, vel );
	}

	void Accelerate( const float *wishdir, float wishspeed, float accel ) {
		const float add = wishspeed - Dot( vel, wishdir );
		if ( add <= 0 ) {
			return;
		}
		float a = accel * dt * wishspeed;
		a = a > add ? add : a;
		Ma( vel, a, wishdir, vel );
	}

	void Axes( float *fwd, float *right ) {
		const float y = yaw * (float)M_PI / 180.0f;
		fwd[0] = cosf( y );
		fwd[1] = sinf( y );
		fwd[2] = 0;
		right[0] = sinf( y );
		right[1] = -cosf( y );
		right[2] = 0;
	}

	int SlideMove( int gravity ) {
		float primal[3], endVel[3], planes[MAX_CLIP_PLANES][3];
		Copy( vel, primal );
		Copy( vel, endVel );
		if ( gravity ) {
			endVel[2] -= w->gravity * dt;
			vel[2] = ( vel[2] + endVel[2] ) * 0.5f;
			primal[2] = endVel[2];
			if ( groundPlane ) {
				Clip( vel, groundN, vel, OVERCLIP );
			}
		}
		float timeLeft = dt;
		int np = 0;
		if ( groundPlane ) {
			Copy( groundN, planes[np++] );
		}
		Normalize2( vel, planes[np++] );
		int bump;
		for ( bump = 0; bump < 4; bump++ ) {
			float end[3];
			Ma( org, timeLeft, vel, end );
			coopSimTrace_t tr;
			Trace( org, end, &tr );
			if ( tr.allSolid ) {
				vel[2] = 0;
				return 1;
			}
			if ( tr.fraction > 0 ) {
				Copy( tr.endpos, org );
			}
			if ( tr.fraction == 1.0f ) {
				break;
			}
			timeLeft -= timeLeft * tr.fraction;
			if ( np >= MAX_CLIP_PLANES ) {
				vel[0] = vel[1] = vel[2] = 0;
				return 1;
			}
			int i;
			for ( i = 0; i < np; i++ ) {
				if ( Dot( tr.normal, planes[i] ) > 0.99f ) {
					Ma( vel, 1, tr.normal, vel );
					break;
				}
			}
			if ( i < np ) {
				continue;
			}
			Copy( tr.normal, planes[np++] );
			for ( i = 0; i < np; i++ ) {
				if ( Dot( vel, planes[i] ) >= 0.1f ) {
					continue;
				}
				float clipV[3], endClipV[3];
				Clip( vel, planes[i], clipV, OVERCLIP );
				Clip( endVel, planes[i], endClipV, OVERCLIP );
				for ( int j = 0; j < np; j++ ) {
					if ( j == i || Dot( clipV, planes[j] ) >= 0.1f ) {
						continue;
					}
					Clip( clipV, planes[j], clipV, OVERCLIP );
					Clip( endClipV, planes[j], endClipV, OVERCLIP );
					if ( Dot( clipV, planes[i] ) >= 0 ) {
						continue;
					}
					float dir[3];
					Cross( planes[i], planes[j], dir );
					Normalize( dir );
					Scale( dir, Dot( dir, vel ), clipV );
					Scale( dir, Dot( dir, endVel ), endClipV );
					for ( int k = 0; k < np; k++ ) {
						if ( k == i || k == j || Dot( clipV, planes[k] ) >= 0.1f ) {
							continue;
						}
						vel[0] = vel[1] = vel[2] = 0;
						return 1;
					}
				}
				Copy( clipV, vel );
				Copy( endClipV, endVel );
				break;
			}
		}
		if ( gravity ) {
			Copy( endVel, vel );
		}
		if ( pmTime ) {
			Copy( primal, vel );
		}
		return bump != 0;
	}

	void StepSlideMove( int gravity ) {
		float startO[3], startV[3];
		Copy( org, startO );
		Copy( vel, startV );
		if ( !SlideMove( gravity ) ) {
			return;
		}
		float down[3] = { startO[0], startO[1], startO[2] - STEPSIZE };
		coopSimTrace_t tr;
		Trace( startO, down, &tr );
		if ( vel[2] > 0 && ( tr.fraction == 1.0f || tr.normal[2] < MIN_WALK_NORMAL ) ) {
			return;
		}
		if ( vel[0] == 0 && vel[1] == 0 ) {
			return;
		}
		float downO[3], downV[3];
		Copy( org, downO );
		Copy( vel, downV );
		float up[3] = { startO[0], startO[1], startO[2] + STEPSIZE };
		Trace( startO, up, &tr );
		if ( tr.allSolid || tr.startSolid || tr.fraction == 0 ) {
			return;
		}
		Copy( tr.endpos, up );
		Copy( up, org );
		Copy( startV, vel );
		SlideMove( gravity );
		const float dx = up[0] - org[0], dy = up[1] - org[1];
		float dd[3] = { downO[0] - startO[0], downO[1] - startO[1], downO[2] - startO[2] };
		float du[3] = { up[0] - org[0], up[1] - org[1], up[2] - org[2] };
		if ( fabsf( dx ) < 0.1f && fabsf( dy ) < 0.1f && Dot( dd, dd ) > Dot( du, du ) ) {
			Copy( downO, org );			// the plain slide went further
			Copy( downV, vel );
			return;
		}
		float pd[3] = { org[0], org[1], org[2] - STEPSIZE };
		Trace( org, pd, &tr );
		if ( !tr.allSolid ) {
			Copy( tr.endpos, org );
		}
		if ( tr.fraction < 1.0f ) {
			Clip( vel, tr.normal, vel, OVERCLIP );
		}
	}

	void AirMove() {
		CheckJump();
		Friction();
		float fwd[3], right[3], wish[3];
		Axes( fwd, right );
		wish[0] = fwd[0] * f + right[0] * r;
		wish[1] = fwd[1] * f + right[1] * r;
		wish[2] = 0;
		float wishspeed = Normalize( wish );
		if ( Dot( vel, wish ) < 0 ) {
			wishspeed *= 1.35f;
		}
		Accelerate( wish, wishspeed, 4 );
		if ( groundPlane ) {
			Clip( vel, groundN, vel, OVERCLIP );
		}
		if ( L >= 1 && fjzSet && vel[2] > 0 && org[2] - fjz + vel[2] * dt >= kHeight[L] ) {
			vel[2] = 0;				// the apex cap, held or not
		}
		StepSlideMove( 1 );
	}

	void WalkMove() {
		if ( CheckJump() ) {
			AirMove();
			return;
		}
		Friction();
		int m = f < 0 ? -f : f;
		m = ( r < 0 ? -r : r ) > m ? ( r < 0 ? -r : r ) : m;
		m = ( u < 0 ? -u : u ) > m ? ( u < 0 ? -u : u ) : m;
		const float scale = m ? RUN_SPEED * m / ( 127.0f * sqrtf( (float)( f * f + r * r + u * u ) ) ) : 0;
		float fwd[3], right[3], wish[3];
		Axes( fwd, right );
		Clip( fwd, groundN, fwd, OVERCLIP );
		Clip( right, groundN, right, OVERCLIP );
		Normalize( fwd );
		Normalize( right );
		for ( int i = 0; i < 3; i++ ) {
			wish[i] = fwd[i] * f + right[i] * r;
		}
		const float wishspeed = Normalize( wish ) * scale;
		Accelerate( wish, wishspeed, 12 );
		const float vlen = Length( vel );
		Clip( vel, groundN, vel, OVERCLIP );
		Normalize( vel );
		Scale( vel, vlen, vel );
		if ( vel[0] == 0 && vel[1] == 0 ) {
			return;
		}
		StepSlideMove( 0 );
	}

	// ClientThink before Pmove: the levitation drain (level time moves on server frames)
	void ForceThink( int levelTime ) {
		if ( !levActive ) {
			return;
		}
		if ( ground && !fjzSet ) {
			levActive = 0;
		} else if ( ForceJumpingUp() && u > 10 ) {
			if ( levDeb < levelTime ) {
				fp = fp - 5 < 0 ? 0 : fp - 5;
				levDeb = levelTime + 100;
			}
			fjc = 1;
		} else {
			levActive = 0;
		}
	}

	void Pmove() {
		Copy( vel, prevVel );
		const float before[3] = { org[0], org[1], org[2] };
		if ( u < 10 ) {
			jumpHeld = 0;
		}
		GroundTrace();
		if ( pmTime ) {
			pmTime = pmTime - w->stepMs > 0 ? pmTime - w->stepMs : 0;
		}
		if ( walking ) {
			WalkMove();
		} else {
			AirMove();
		}
		if ( org[0] != before[0] || org[1] != before[1] || org[2] != before[2] ) {
			GroundTrace();
		}
		if ( ground ) {
			fjzSet = jzSet = 0;
			jumping = 0;
		}
	}
};

int CoopJumpSim_Run( const coopSimWorld_t *w, const coopJumpPlan_t *p, const float startFeet[3], const float startVel[3],
	coopJumpResult_t *out ) {
	memset( out, 0, sizeof( *out ) );
	Sim s;
	memset( &s, 0, sizeof( s ) );
	s.w = w;
	s.res = out;
	s.dt = w->stepMs / 1000.0f;
	Copy( startFeet, s.org );
	s.org[2] -= w->mins[2];
	if ( startVel ) {
		Copy( startVel, s.vel );
	}
	s.L = p->L < 0 ? 0 : p->L > 3 ? 3 : p->L;
	s.fp = p->forcePoints;
	s.yaw = p->yaw;
	s.groundN[2] = 1;
	s.ground = 1;			// the bot stands (the executor starts a run-up only on the ground)
	s.walking = s.groundPlane = 1;
	const float yr = p->yaw * (float)M_PI / 180.0f;
	const float fx = cosf( yr ), fy = sinf( yr );
	const float runLen = sqrtf( ( startFeet[0] - p->to[0] ) * ( startFeet[0] - p->to[0] )
		+ ( startFeet[1] - p->to[1] ) * ( startFeet[1] - p->to[1] ) );
	const int stick = CoopJumpSim_Stick( p->speed );
	const int standing = p->speed < 10 || runLen < 8;
	int phase = 0;			// 0 wait, 1 run-up, 2 air
	int pressMs = 0, released = 0, leftGround = 0, frame = -1;
	float apex = -1e30f;
	out->result = COOPSIM_TIMEOUT;
	for ( int t = 0; t < 6000 + p->startDelayMs; t += w->stepMs ) {
		s.timeMs = t;
		const float feetZ = s.org[2] + w->mins[2];
		if ( t / w->decideMs != frame ) {
			// a server frame: the executor decides (Bot_JumpStep), on the state the frame sees
			frame = t / w->decideMs;
			const int ft = frame * w->decideMs;
			const float along = ( p->to[0] - s.org[0] ) * fx + ( p->to[1] - s.org[1] ) * fy;
			if ( phase == 0 ) {
				s.f = s.r = s.u = 0;
				if ( ft >= p->startDelayMs ) {
					phase = 1;
				}
			}
			if ( phase == 1 ) {
				s.r = 0;
				s.u = 0;
				s.f = stick;
				s.yaw = p->yaw;
				if ( s.ground && along <= ( standing ? 12 : 8 ) ) {
					s.u = 127;			// the press
					phase = 2;
					pressMs = ft;
					out->pressMs = ft;
					Copy( s.org, out->pressPos );
					out->pressPos[2] += w->mins[2];
					out->pressSpeed = sqrtf( s.vel[0] * s.vel[0] + s.vel[1] * s.vel[1] );
				} else if ( along < -16 ) {
					out->result = COOPSIM_NO_PRESS;
					break;
				} else if ( ft - p->startDelayMs > 5000 ) {
					out->result = COOPSIM_NO_PRESS;
					break;
				}
			} else if ( phase == 2 ) {
				const int elapsed = ft - pressMs;
				if ( elapsed > 0 ) {
					const int stop = released || elapsed >= p->holdMs || ( p->useReleaseZ && feetZ >= p->releaseZ );
					if ( stop && !released ) {
						released = 1;
						out->heldMs = elapsed;
					}
					s.u = released ? 0 : 127;
				}
				s.f = stick;
				s.yaw = p->yaw;
				if ( p->turnMs > 0 && elapsed >= p->turnMs ) {
					s.yaw = atan2f( p->aim[1] - s.org[1], p->aim[0] - s.org[0] ) * 180.0f / (float)M_PI;
				}
				if ( out->numArc < COOPSIM_MAX_ARC ) {
					Copy( s.org, out->arc[out->numArc] );
					out->arc[out->numArc][2] += w->mins[2];
					out->arcMs[out->numArc++] = ft;
				}
				if ( elapsed > p->holdMs + 3000 ) {
					out->result = COOPSIM_TIMEOUT;
					break;
				}
			}
		}
		s.ForceThink( frame * w->decideMs );
		s.Pmove();
		out->steps++;
		if ( s.stuck ) {
			out->result = COOPSIM_STUCK;
			break;
		}
		const float fz = s.org[2] + w->mins[2];
		if ( phase == 2 ) {
			apex = fz > apex ? fz : apex;
			if ( !s.ground ) {
				leftGround = 1;
			} else if ( leftGround ) {
				out->result = COOPSIM_LANDED;
				out->landMs = t + w->stepMs;
				Copy( s.groundN, out->landNormal );
				break;
			}
			if ( p->failBelowZ != 0 && fz < p->failBelowZ ) {
				out->result = COOPSIM_FELL;
				break;
			}
		}
	}
	if ( !released && phase == 2 ) {
		out->heldMs = out->landMs - pressMs;
	}
	Copy( s.org, out->land );
	out->land[2] += w->mins[2];
	out->apexZ = apex;
	out->hurt = s.hurt;
	out->fallDelta = s.fallDelta;
	return out->result;
}
