#ifndef TIDALSAVED_H
#define TIDALSAVED_H

#include "tidal.h"

// A device-local collection stored on the selected card. No network calls.
bool tidalsaved_snapshot_store(const char *root, const char *scope, int list, const tidal_album_t *rows, int count, bool more, const char *cursor);
int tidalsaved_snapshot_load(const char *root, const char *scope, int list, tidal_album_t *rows, int max, bool *more, char cursor[512]);
bool tidalsaved_favourite_history(const char *root, const char *scope, const long *current, int count,
	const long *albums, bool *seen, int tracks);
bool tidalsaved_has(const char *root, const char *id);
bool tidalsaved_set(const char *root, const tidal_album_t *album, bool saved);
// Returns zero for a new/empty collection, or -1 if the card cannot be read.
int tidalsaved_list(const char *root, int offset, tidal_album_t *out, int max);

bool tidalsaved_playlist_set(const char *root, const char *id, const char *name, const long *tracks, int count);
int tidalsaved_playlists(const char *root, int offset, tidal_playlist_t *out, int max);
int tidalsaved_playlist_tracks(const char *root, const char *id, int offset, long *out, int max);

#endif
