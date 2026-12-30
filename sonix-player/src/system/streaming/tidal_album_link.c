#include "tidal_album_link.h"
#include "tidalcache.h"
#include "src/system/core/lang.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

static int link_album_page(const tidal_album_t *albums, int count, tidal_track_t *tracks) {
	int kept[TIDAL_PAGE_LIMIT];
	const char *ids[TIDAL_PAGE_LIMIT] = {0};
	for (int i = 0; i < count; i++) ids[i] = albums[i].id_text;
	tidalcache_kept_album_counts(ids, kept, count);
	int linked = 0;
	bool failed = false;
	for (int i = 0; i < count; i++) {
		const tidal_album_t *album = &albums[i];
		if ((album->track_count > 0 && kept[i] >= album->track_count) || !tidalcache_has_album_folder(album)) continue;
		for (int offset = 0; offset < 1000; offset += TIDAL_PAGE_LIMIT) {
			int n = tidal_album_tracks_known(album, offset, tracks, TIDAL_PAGE_LIMIT);
			if (n < 0) { failed = true; break; }
			linked += tidalcache_link_album_tracks(album, tracks, n);
			if (n < TIDAL_PAGE_LIMIT || (album->track_count > 0 && offset + n >= album->track_count)) break;
		}
	}
	return failed ? -linked - 1 : linked;
}

int tidal_link_list_albums(const tidal_album_t *result_albums, int visible, bool all_favourites, char *error, size_t cap) {
	tidal_album_t *albums = calloc(TIDAL_PAGE_LIMIT, sizeof(*albums));
	tidal_track_t *tracks = calloc(TIDAL_PAGE_LIMIT, sizeof(*tracks));
	int linked = 0;
	bool failed = !albums || !tracks;
	if (!failed) {
		for (int offset = 0; offset < 5000; offset += TIDAL_PAGE_LIMIT) {
			int n;
			if (offset < visible) {
				n = visible - offset < TIDAL_PAGE_LIMIT ? visible - offset : TIDAL_PAGE_LIMIT;
				memcpy(albums, result_albums + offset, (size_t)n * sizeof(*albums));
			} else {
				if (!all_favourites) break;
				n = tidal_favorite_albums(offset, albums, TIDAL_PAGE_LIMIT);
				if (n < 0) { failed = true; break; }
			}
			int added = link_album_page(albums, n, tracks);
			linked += added < 0 ? -added - 1 : added;
			failed |= added < 0;
			if (n < TIDAL_PAGE_LIMIT) break;
		}
	}
	free(albums);
	free(tracks);
	if (failed) {
		int n = snprintf(error, cap, tr("tidal_linked_tracks"), linked);
		if (n >= 0 && (size_t)n < cap) snprintf(error + n, cap - (size_t)n, "\n%s", tr("tidal_change_refused"));
	}
	return linked;
}
