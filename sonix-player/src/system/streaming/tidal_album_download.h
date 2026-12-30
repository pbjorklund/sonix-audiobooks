#pragma once

#include <stdbool.h>

enum { TIDAL_ALBUM_FAVOURITES = 1, TIDAL_ALBUM_SAVED = 2 };

typedef struct {
	int favourites, saved, queued, linked;
	int unavailable, empty, excluded, failed, last_status;
	int missing_albums, missing_tracks;
	unsigned failed_lists;
	bool local_error, no_space, queue_full, offline, signed_out;
} tidal_album_result_t;

// Collect metadata independently of the page's browsing worker. The callback
// receives a value copy on the collection thread, unless the batch was cancelled.
bool tidal_album_download_start(const char *root, unsigned sources, void (*report)(tidal_album_result_t));
