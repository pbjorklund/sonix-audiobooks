#include "tidal_kept_index.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "tidalcache.h"
#include "tidalsaved.h"

#define KEPT_SCOPE "kept-albums-v2"
#define KEPT_LIST 3

// Transient streams and artwork share the cache directory. Key the snapshot
// on keep markers, not the directory mtime or exFAT's mount-local inode numbers.
static bool stamp(const char *root, char out[512]) {
	char path[512];
	if (!root || !*root || snprintf(path, sizeof(path), "%s/" TIDALCACHE_DIR, root) >= (int)sizeof(path)) return false;
	DIR *dir = opendir(path);
	if (!dir && errno != ENOENT) return false;
	uint64_t sum = 0;
	unsigned count = 0;
	bool ok = true;
	if (dir) {
		for (;;) {
			errno = 0;
			struct dirent *entry = readdir(dir);
			if (!entry) { ok = errno == 0; break; }
			const char *dot = strrchr(entry->d_name, '.');
			if (!dot || strcmp(dot, ".keep")) continue;
			struct stat st;
			if (fstatat(dirfd(dir), entry->d_name, &st, 0) != 0) { ok = false; break; }
			uint64_t hash = UINT64_C(14695981039346656037);
			for (const unsigned char *p = (const unsigned char *)entry->d_name; *p; p++)
				hash = (hash ^ *p) * UINT64_C(1099511628211);
			hash = (hash ^ (uint64_t)st.st_size) * UINT64_C(1099511628211);
			hash = (hash ^ (uint64_t)st.st_mtim.tv_sec) * UINT64_C(1099511628211);
			sum += (hash ^ (uint64_t)st.st_mtim.tv_nsec) * UINT64_C(1099511628211);
			count++;
		}
		closedir(dir);
	}
	return ok && snprintf(out, 512, "markers:%u:%016" PRIx64, count, sum) > 0;
}

// Only the TIDAL list worker calls these. The revision also notices in-process
// changes on cards with timestamps too coarse to detect a quick replacement.
static bool seen;
static unsigned last_revision;

int tidal_kept_albums_snapshot(const char *root, tidal_album_t *out, int max, bool *refresh) {
	char current[512], saved[512];
	bool more;
	unsigned revision = tidalcache_kept_revision();
	int n = tidalsaved_snapshot_load(root, KEPT_SCOPE, KEPT_LIST, out, max, &more, saved);
	*refresh = n < 0 || (more && n != max) || (seen && revision != last_revision) ||
		!stamp(root, current) || strcmp(current, saved) || revision != tidalcache_kept_revision();
	if (!*refresh) for (int i = 0; i < n; i++) if (!out[i].disk_bytes) { *refresh = true; break; }
	if (!*refresh) { seen = true; last_revision = revision; }
	return n < 0 ? 0 : n;
}

int tidal_kept_albums_scan(const char *root, tidal_album_t *out, int max, bool (*should_yield)(void)) {
	if (should_yield && should_yield()) return -1;
	char before[512], after[512];
	unsigned revision = tidalcache_kept_revision();
	bool reusable = stamp(root, before);
	int n = tidalcache_kept_groups(out, max, 0, false, NULL, should_yield);
	if (should_yield && should_yield()) return -1;
	if (n >= 0 && reusable && stamp(root, after) && !strcmp(before, after) && revision == tidalcache_kept_revision() &&
		tidalsaved_snapshot_store(root, KEPT_SCOPE, KEPT_LIST, out, n, n == max, before)) {
		seen = true;
		last_revision = revision;
	}
	return n;
}
