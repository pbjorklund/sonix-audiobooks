#ifndef TIDAL_KEPT_INDEX_H
#define TIDAL_KEPT_INDEX_H

#include "tidal.h"

// Returns the last page immediately, including when a fresh scan is needed.
int tidal_kept_albums_snapshot(const char *root, tidal_album_t *out, int max, bool *refresh);
int tidal_kept_albums_scan(const char *root, tidal_album_t *out, int max, bool (*should_yield)(void));

#endif
