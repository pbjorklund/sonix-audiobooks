#ifndef TIDAL_KEPT_INDEX_H
#define TIDAL_KEPT_INDEX_H

#include "tidal.h"

// The first Downloads album page, keyed by the kept directory on this card.
int tidal_kept_albums_first(const char *root, tidal_album_t *out, int max);

#endif
