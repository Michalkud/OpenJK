// Checks the C++ forward pass against the outputs torch gave for the header's golden rows.
//   c++ -O2 -std=c++11 -I code/coop tools/coop/jumplab/parity_test.cpp -o /tmp/jumpparity && /tmp/jumpparity
#include <cmath>
#include <cstdio>
#include "coop_jumpmodel.h"
#include "coop_jumpmodel_eval.h"

int main()
{
#if !COOPJUMP_MODEL_TRAINED
	printf( "placeholder header: no model\n" );
	return 0;
#else
	float worst = 0.0f;
	for ( int r = 0; r < COOPJUMP_MODEL_GOLDEN; r++ ) {
		float out[COOPJUMP_MODEL_OUTPUTS];
		CoopJump_ModelEval( kJumpGoldenIn[r], out );
		for ( int k = 0; k < COOPJUMP_MODEL_OUTPUTS; k++ ) {
			float d = std::fabs( out[k] - kJumpGoldenOut[r][k] );
			if ( d > worst ) worst = d;
		}
	}
	printf( "%d golden rows, largest difference %g -> %s\n", COOPJUMP_MODEL_GOLDEN, worst, worst < 1e-4f ? "OK" : "FAIL" );
	return worst < 1e-4f ? 0 : 1;
#endif
}
