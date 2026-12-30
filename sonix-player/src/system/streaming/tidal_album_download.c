#include "tidal_album_download.h"

#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/system/core/utils.h"
#include "src/system/net/network_ready.h"
#include "tidal_album_link.h"
#include "tidal_import.h"
#include "tidalkeep.h"
#include "tidalsaved.h"

typedef struct {
	unsigned token, sources;
	char root[512];
	void (*report)(tidal_album_result_t);
	tidal_album_result_t result;
	tidal_track_t *tracks;
	struct seen_album {
		char id[TIDAL_ID_MAX];
		unsigned sources;
	} *seen;
	size_t count, capacity;
} collection_t;

// A cancelled lookup can still be returning from HTTP. Keep at most one
// catalog reader and one pending restart, without blocking navigation.
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static bool running;
static collection_t *pending;

static bool ready(collection_t *c) {
	if (!tidalkeep_collecting(c->token) || c->result.queue_full || c->result.local_error) return false;
	if (!network_ready()) c->result.offline = true;
	else if (!tidal_logged_in()) c->result.signed_out = true;
	return !c->result.offline && !c->result.signed_out;
}

// Retry only failed reads. A catalogue refusal or a removed album will not
// improve by repeating the request. Stop promptly if the listener cancels.
static bool retry_read(collection_t *c, int attempt) {
	int status = tidal_last_read_status();
	if (attempt >= 2 || (status && status != 200 && status != 408 && status < 500)) return false;
	for (int i = 0; i < (attempt + 1) * 5; i++) {
		if (!tidalkeep_collecting(c->token)) return false;
		nanosleep(&(struct timespec){.tv_nsec = 100000000}, NULL);
	}
	return ready(c);
}

static bool visit_album(collection_t *c, const char *id, const tidal_album_t *hint, unsigned source) {
	if (!ready(c)) return false;
	if (!*id || !strcmp(id, "0")) { c->result.missing_albums++; return true; }
	size_t i = 0;
	while (i < c->count && strcmp(c->seen[i].id, id)) i++;
	if (i == c->count) {
		if (c->count == c->capacity) {
			size_t capacity = c->capacity ? c->capacity * 2 : 64;
			struct seen_album *grown = capacity <= SIZE_MAX / sizeof(*grown) ?
				realloc(c->seen, capacity * sizeof(*grown)) : NULL;
			if (!grown) { c->result.queue_full = true; return false; }
			c->seen = grown;
			c->capacity = capacity;
		}
		c->seen[i].sources = 0;
		snprintf(c->seen[i].id, sizeof(c->seen[i].id), "%s", id);
		c->count++;
	}
	unsigned previous = c->seen[i].sources;
	if (previous & source) return true;
	c->seen[i].sources |= source;
	if (source == TIDAL_ALBUM_FAVOURITES) c->result.favourites++;
	else c->result.saved++;
	if (previous) return true; // also on the other list

	for (int offset = 0; offset <= INT_MAX - TIDAL_PAGE_LIMIT; offset += TIDAL_PAGE_LIMIT) {
		if (!ready(c)) return false;
		int n, attempt = 0;
		do {
			n = hint ? tidal_album_tracks_known(hint, offset, c->tracks, TIDAL_PAGE_LIMIT) :
				tidal_album_tracks(id, offset, c->tracks, TIDAL_PAGE_LIMIT);
		} while (n < 0 && retry_read(c, attempt++));
		if (n < 0) {
			int status = tidal_last_read_status();
			if (!offset && (status == 404 || status == 410)) c->result.unavailable++;
			else {
				c->result.failed++;
				c->result.last_status = status;
			}
			return true; // one missing album must not hide the rest of the library
		}
		if (!n && !offset) c->result.empty++;
		if (!ready(c)) return false;
		bool complete = !offset && n > 1 && (!hint || !hint->track_count ? n < TIDAL_PAGE_LIMIT : n == hint->track_count);
		if (!tidal_import_page(c->tracks, n, c->token, &c->result.linked, complete)) {
			c->result.local_error = true;
			c->result.no_space = tidalkeep_low_space();
			return false;
		}
		for (int j = 0; j < n; j++) {
			if (c->tracks[j].id <= 0) { c->result.missing_tracks++; continue; }
			if (!c->tracks[j].streamable) { c->result.excluded++; continue; }
			// Fill gaps only. Existing downloads, playlist copies and imports stay put.
			tidalkeep_enqueue_result_t result = tidalkeep_collect(c->token, &c->tracks[j]);
			if (result == TIDALKEEP_REJECTED) { c->result.queue_full = true; return false; }
			c->result.queued += result == TIDALKEEP_ADDED;
		}
		if (n < TIDAL_PAGE_LIMIT) return true;
	}
	return false;
}

static bool visit_saved(const char *id, void *user) {
	return visit_album(user, id, NULL, TIDAL_ALBUM_SAVED);
}

static bool collect_pages(collection_t *c, tidal_album_t *page, unsigned source) {
	bool local = source == TIDAL_ALBUM_SAVED;
	for (int offset = 0; offset <= INT_MAX - TIDAL_PAGE_LIMIT; offset += TIDAL_PAGE_LIMIT) {
		if (!ready(c)) return false;
		int n, attempt = 0;
		do {
			n = local ? tidalsaved_list(c->root, offset, page, TIDAL_PAGE_LIMIT) :
				tidal_favorite_albums(offset, page, TIDAL_PAGE_LIMIT);
		} while (!local && n < 0 && retry_read(c, attempt++));
		if (n < 0) return false;
		for (int i = 0; i < n; i++) {
			if (!visit_album(c, page[i].id_text, local ? NULL : &page[i], source)) return false;
		}
		if (n < TIDAL_PAGE_LIMIT) return true;
	}
	return false;
}

static void collect(collection_t *c) {
	tidal_album_t *page = calloc(TIDAL_PAGE_LIMIT, sizeof(*page));
	c->tracks = calloc(TIDAL_PAGE_LIMIT, sizeof(*c->tracks));
	if (!page || !c->tracks) c->result.queue_full = true;
	if ((c->sources & TIDAL_ALBUM_FAVOURITES) && ready(c) && !collect_pages(c, page, TIDAL_ALBUM_FAVOURITES) && ready(c)) {
		c->result.failed_lists |= TIDAL_ALBUM_FAVOURITES;
		c->result.last_status = tidal_last_read_status();
	}
	if ((c->sources & TIDAL_ALBUM_SAVED) && ready(c)) {
		// A failed Favourite lookup must not consume the Saved list's retries.
		// Replaying a cursor walk skips IDs already visited on earlier pages.
		int attempt = 0;
		while (!tidal_saved_album_visit(visit_saved, c)) {
			if (!ready(c)) break;
			if (retry_read(c, attempt++)) continue;
			c->result.failed_lists |= TIDAL_ALBUM_SAVED;
			c->result.last_status = tidal_last_read_status();
			break;
		}
		if (ready(c) && !collect_pages(c, page, TIDAL_ALBUM_SAVED) && ready(c)) c->result.local_error = true;
	}
	free(c->tracks);
	free(c->seen);
	free(page);
	if (tidalkeep_end_collection(c->token) && c->report) c->report(c->result);
}

static void *collect_worker(void *unused) {
	(void)unused;
	thread_be_background("tidal albums");
	for (;;) {
		pthread_mutex_lock(&lock);
		collection_t *c = pending;
		pending = NULL;
		if (!c) running = false;
		pthread_mutex_unlock(&lock);
		if (!c) return NULL;
		collect(c);
		free(c);
	}
}

bool tidal_album_download_start(const char *root, unsigned sources, void (*report)(tidal_album_result_t)) {
	if (!root || !*root || !sources || !network_ready() || !tidal_logged_in()) return false;
	collection_t *c = calloc(1, sizeof(*c));
	if (!c) return false;
	if (snprintf(c->root, sizeof(c->root), "%s", root) >= (int)sizeof(c->root)) { free(c); return false; }
	c->sources = sources;
	c->report = report;
	pthread_mutex_lock(&lock);
	c->token = tidalkeep_begin_collection();
	if (!c->token) {
		pthread_mutex_unlock(&lock);
		free(c);
		return false;
	}
	free(pending); // only a cancelled request can still be pending here
	pending = c;
	if (!running) {
		pthread_t thread;
		running = pthread_create(&thread, NULL, collect_worker, NULL) == 0;
		if (running) pthread_detach(thread);
		else {
			pending = NULL;
			tidalkeep_end_collection(c->token);
			free(c);
		}
	}
	bool ok = running;
	pthread_mutex_unlock(&lock);
	return ok;
}
