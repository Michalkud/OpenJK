#include "coop_skip.h"

void CoopSkip_Begin( coopSkip_t *s, int hasScript ) {
	s->bare = !hasScript;
	s->due = 0;
}

void CoopSkip_End( coopSkip_t *s ) {
	s->bare = 0;
	s->due = 0;
}

void CoopSkip_ScriptNamed( coopSkip_t *s, int skipping, int inCamera, const char *script ) {
	if ( !s->bare || !skipping || !inCamera || !script || !script[0] ) {
		return;		// the skip began with a script (or none goes on), or the cutscene cleared its script
	}
	s->bare = 0;
	s->due = 1;
}

int CoopSkip_TakeDue( coopSkip_t *s, int skipping, int inCamera ) {
	if ( !s->due ) {
		return 0;
	}
	s->due = 0;
	return skipping && inCamera;
}
