#include "tidal_kept_rows.h"
#include <pthread.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <strings.h>

// Serialize cold scans, but never block the UI's non-waiting badge lookup.
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static kept_entry_t *rows;
static int count;
static unsigned revision;

// Six negative audio/partial-file probes per stale marker are especially
// expensive in a large exFAT cache directory. One directory pass rules
// out legacy cache files entirely on modern, fully published cards.
bool tidal_has_loose_audio(DIR *dir) {
	struct dirent *entry;
	bool found = false;
	while (errno = 0, (entry = readdir(dir)) != NULL) {
		const char *ext = strrchr(entry->d_name, '.');
		if (ext && (!strcasecmp(ext, ".flac") || !strcasecmp(ext, ".m4a") || !strcasecmp(ext, ".mp3"))) {
			found = true;
			break;
		}
	}
	if (errno) found = true;
	rewinddir(dir);
	return found;
}

// Startup already resolves every marker to migrate old downloads. Keep the
// sorted rows from that pass. Migration itself still checks the live path
// and invalidates the revision if it publishes anything.
bool tidal_prime_rows(const char *music_dir, void (*migrate)(long)) {
	tidalcache_reset_album_counts();
	kept_entry_t *entries;
	int n = tidal_borrow_rows(&entries, NULL);
	if (n < 0) return false;
	size_t len = strlen(music_dir);
	for (int i = 0; i < n; i++) {
		const char *path = entries[i].path;
		if (strncmp(path, music_dir, len) || path[len] != '/' || !strchr(path + len + 1, '/'))
			migrate(entries[i].id);
	}
	tidal_release_rows();
	return true;
}

int tidal_borrow_rows(kept_entry_t **out, bool (*should_yield)(void)) {
	pthread_mutex_lock(&lock);
	unsigned current = tidalcache_kept_revision();
	if (!rows || revision != current) {
		free(rows);
		rows = NULL;
		count = tidal_scan_rows(&rows, should_yield);
		if (count < 0 || current != tidalcache_kept_revision()) {
			free(rows);
			rows = NULL;
			pthread_mutex_unlock(&lock);
			return -1;
		}
		revision = current;
	}
	*out = rows;
	return count;
}

void tidal_release_rows(void) {
	// Scans grow by powers of two. Retain at most 2048 entries (~2.4 MiB).
	if (count > 2048) {
		free(rows);
		rows = NULL;
	}
	pthread_mutex_unlock(&lock);
}
