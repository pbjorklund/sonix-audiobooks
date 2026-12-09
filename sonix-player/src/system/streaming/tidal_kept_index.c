#include "tidal_kept_index.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "tidalcache.h"
#include "tidalsaved.h"

#define KEPT_SCOPE "kept-albums-v2"
#define KEPT_LIST 3

static bool stamp(const char *root, char out[512]) {
	char path[512];
	struct stat st;
	// The SQLite database is already card-local. exFAT inode numbers are
	// assigned at mount time, so including them would discard every reboot hit.
	return root && *root && (size_t)snprintf(path, sizeof(path), "%s/" TIDALCACHE_DIR, root) < sizeof(path) &&
		stat(path, &st) == 0 && S_ISDIR(st.st_mode) && snprintf(out, 512, "%lld:%ld:%lld",
			(long long)st.st_mtim.tv_sec, st.st_mtim.tv_nsec, (long long)st.st_size) > 0;
}

int tidal_kept_albums_first(const char *root, tidal_album_t *out, int max) {
	// The list worker is the owner. A known in-process change takes priority
	// over the directory timestamp, which can have coarse granularity on FAT.
	static bool seen;
	static unsigned last_generation;
	char before[512], after[512], saved[512];
	unsigned generation = tidalcache_kept_revision();
	bool reusable = stamp(root, before);
	bool invalidated = seen && generation != last_generation;
	seen = true;
	last_generation = generation;
	if (reusable && !invalidated) {
		bool more;
		int n = tidalsaved_snapshot_load(root, KEPT_SCOPE, KEPT_LIST, out, max, &more, saved);
		if (n >= 0 && !strcmp(before, saved) && (!more || n == max) && generation == tidalcache_kept_revision()) return n;
	}
	int n = tidalcache_kept_groups(out, max, 0, false, NULL);
	if (n >= 0 && reusable && generation == tidalcache_kept_revision() && stamp(root, after) && !strcmp(before, after))
		tidalsaved_snapshot_store(root, KEPT_SCOPE, KEPT_LIST, out, n, n == max, before);
	return n;
}
