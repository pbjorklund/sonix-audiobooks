#pragma once

#include "tidal.h"
#include "src/system/library/metadata.h"

// Only complete files in the selected card's Music tree.
bool tidal_import_safe_file(const char *candidate);
// Resolve Music index spelling and exclude files with their own sidecars.
bool tidal_import_path(const char *indexed, const char *album_id, char path[512]);

// A filename must not override a conflicting track, album or disc tag.
bool tidal_import_matches(const song_metadata_t *tags, const tidal_track_t *track);

// Filename reuse cannot override contradictory tags.
bool tidal_import_consistent(const song_metadata_t *tags, const tidal_track_t *track);

// Only a complete album can establish identity without a track or edition ID.
bool tidal_import_page(const tidal_track_t *tracks, int count, unsigned token, int *linked, bool complete);

// Worker-only. Look up one album page in Music and check the actual files
// after releasing the library lock. Zero token is the single transfer worker.
// Keep the successful count even if the card fills partway through a page.
bool tidal_import_link(const tidal_track_t *tracks, int count, unsigned token, int *linked);
