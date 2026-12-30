#pragma once
#include "src/system/core/json.h"

#define TIDAL_CLEANUP_LIMIT 5000

typedef struct {
	long ids[TIDAL_CLEANUP_LIMIT];
	int count, total;
} tidal_favourites_t;

int tidal_cleanup_fetch(tidal_favourites_t *set);
int tidal_cleanup_page(const json_doc_t *doc, tidal_favourites_t *set, int offset, int limit);
// Serial TIDAL worker only. A preview authorizes no deletion by itself.
int tidal_cleanup_run(const char *root, bool confirmed);
