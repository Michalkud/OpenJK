#include "coop_test.h"

#include <cstring>

std::vector<CoopTest> &CoopTestRegistry() { static std::vector<CoopTest> r; return r; }
int g_coopTestFailures = 0;

// CoopTests [part of a name]: only the tests whose name has it (the ones a change can affect)
int main( int argc, char **argv ) {
	int failedTests = 0, ran = 0;
	for ( const CoopTest &t : CoopTestRegistry() ) {
		if ( argc > 1 && !std::strstr( t.name, argv[1] ) ) {
			continue;
		}
		ran++;
		const int before = g_coopTestFailures;
		t.fn();
		const bool ok = g_coopTestFailures == before;
		std::printf( "%s %s\n", ok ? "[PASS]" : "[FAIL]", t.name );
		if ( !ok ) failedTests++;
	}
	std::printf( "%d tests, %d failed\n", ran, failedTests );
	return failedTests ? 1 : 0;
}
