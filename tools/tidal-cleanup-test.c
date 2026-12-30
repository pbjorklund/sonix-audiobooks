#include "src/system/streaming/tidal_cleanup.h"
#include "src/system/streaming/tidal_kept_rows.h"
#include "src/system/streaming/tidalkeep.h"
#include "src/system/audio/audio.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *scope = "1:SE";
static unsigned revision, removed;
static bool busy, playing;
static const char *first = "{\"totalNumberOfItems\":2,\"items\":[{\"item\":{\"id\":12}}]}";
static const char *last = "{\"totalNumberOfItems\":2,\"items\":[{\"id\":13}]}";
static const char *changed = "{\"totalNumberOfItems\":1,\"items\":[{\"id\":13}]}";
static const char *page, *next;

void tidal_collection_scope(char *out, size_t cap) { snprintf(out, cap, "%s", scope); }
unsigned tidalcache_kept_revision(void) { return revision; }
bool tidalcache_ready(void) { return true; }
audio_status_t audio_get_status(void) { return playing ? AUDIO_STATUS_PLAYING : AUDIO_STATUS_STOPPED; }
tidalkeep_state_t tidalkeep_state(void) { return (tidalkeep_state_t){.active = busy}; }
bool tidalcache_remove_unfavourited(long track, long album) {
	assert(track == 1 && album == 12);
	revision++;
	removed++;
	return true;
}
int tidal_scan_rows(kept_entry_t **rows, bool (*yield)(void)) {
	(void)yield;
	kept_entry_t data[] = {{.id=1,.album_id="12"}, {.id=2,.album_id="13"}, {.id=3,.album_id="14"},
		{.id=4,.album_id="12",.imported=true}, {.id=5,.album_id="12",.playlist_only=true}, {.id=6,.album_id="12x"}};
	*rows = malloc(sizeof(data));
	memcpy(*rows, data, sizeof(data));
	return 6;
}
int tidal_cleanup_fetch(tidal_favourites_t *set) {
	json_doc_t doc;
	const char *body = set->count ? next : page;
	if (!body || !json_parse(body, &doc)) return -1;
	int n = tidal_cleanup_page(&doc, set, set->count, 1);
	json_free(&doc);
	return n;
}
int main(int argc, char **argv) {
	assert(argc == 2);
	const char *root = argv[1];
	page = first;
	next = last;
	assert(tidal_cleanup_run(root, false) == 0);
	const char *invalid[] = {NULL, first, changed, "{}", "{\"items\":[],\"totalNumberOfItems\":2}",
		"{\"items\":[{}],\"totalNumberOfItems\":2}", "{\"items\":[{\"id\":99999999999}],\"totalNumberOfItems\":2}"};
	for (unsigned i = 0; i < sizeof(invalid)/sizeof(*invalid); i++) {
		next = invalid[i];
		assert(tidal_cleanup_run(root, false) < 0);
	}
	page = changed;
	scope = "2:SE";
	assert(tidal_cleanup_run(root, false) == 0);
	scope = "1:SE";
	assert(tidal_cleanup_run(root, false) == 1);
	page = first;
	next = last;
	assert(tidal_cleanup_run(root, true) < 0); // re-favourited before confirmation
	page = changed;
	assert(tidal_cleanup_run(root, false) == 1);
	revision++;
	assert(tidal_cleanup_run(root, true) < 0);
	assert(tidal_cleanup_run(root, false) == 1);
	playing = true;
	assert(tidal_cleanup_run(root, true) < 0);
	playing = false;
	busy = true;
	assert(tidal_cleanup_run(root, false) < 0);
	busy = false;
	assert(tidal_cleanup_run(root, false) == 1 && !removed);
	assert(tidal_cleanup_run(root, true) == 1 && removed == 1);
	assert(tidal_cleanup_run(root, true) < 0 && removed == 1);
	puts("TIDAL cleanup: paging, ownership, activity, revalidation and protected files passed");
}
