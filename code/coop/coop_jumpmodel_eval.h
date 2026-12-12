// The jump model's forward pass (docs/coop/jumping-model.md 3c). Include after coop_jumpmodel.h.
// raw[24]: the features exactly as tools/coop/jumplab/proto/sim.py features() makes them (before mu/sd).
// out[10]: [0] feasible logit, [1] hold ms / 1000, [2] run speed / 250, [3..7] yaw class logits, [8..9] turn class logits.
#pragma once

#if COOPJUMP_MODEL_TRAINED

static inline void CoopJump_Dense( const float *w, const float *b, const float *in, int nin, float *out, int nout, int relu )
{
	for ( int o = 0; o < nout; o++ ) {
		float s = b[o];
		const float *row = w + o * nin;
		for ( int i = 0; i < nin; i++ ) {
			s += row[i] * in[i];
		}
		out[o] = ( relu && s < 0.0f ) ? 0.0f : s;
	}
}

static inline void CoopJump_ModelEval( const float raw[COOPJUMP_MODEL_FEATURES], float out[COOPJUMP_MODEL_OUTPUTS] )
{
	float x[COOPJUMP_MODEL_FEATURES], h0[COOPJUMP_MODEL_HIDDEN], h1[COOPJUMP_MODEL_HIDDEN], h2[COOPJUMP_MODEL_HIDDEN];
	for ( int i = 0; i < COOPJUMP_MODEL_FEATURES; i++ ) {
		x[i] = ( raw[i] - kJumpMu[i] ) / kJumpSd[i];
	}
	CoopJump_Dense( &kJumpW0[0][0], kJumpB0, x, COOPJUMP_MODEL_FEATURES, h0, COOPJUMP_MODEL_HIDDEN, 1 );
	CoopJump_Dense( &kJumpW1[0][0], kJumpB1, h0, COOPJUMP_MODEL_HIDDEN, h1, COOPJUMP_MODEL_HIDDEN, 1 );
	CoopJump_Dense( &kJumpW2[0][0], kJumpB2, h1, COOPJUMP_MODEL_HIDDEN, h2, COOPJUMP_MODEL_HIDDEN, 1 );
	CoopJump_Dense( &kJumpW3[0][0], kJumpB3, h2, COOPJUMP_MODEL_HIDDEN, out, COOPJUMP_MODEL_OUTPUTS, 0 );
}

#endif
