#include "src/gui/streaming/abs_nav_cache.h"
#include "src/system/streaming/tidal_kept_index.h"
#include "src/system/streaming/tidalcache.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int scans;
static unsigned revision = 1;
static bool yield_now(void) { return true; }
unsigned tidalcache_kept_revision(void) { return revision; }
int tidalcache_kept_groups(tidal_album_t *out, int max, int off, bool artists, const char *artist, bool (*should_yield)(void)) {
	if (should_yield && should_yield()) return -1;
	assert(max == 40 && !off && !artists && !artist);
	*out = (tidal_album_t){.id_text = "album", .title = "Fixture album", .track_count = ++scans, .disk_bytes = 4096};
	return 1;
}

static void retained_groups(const char *root, const char *other) {
	tidal_album_t rows[40];
	bool refresh;
	assert(tidal_kept_albums_snapshot(root, rows, 40, &refresh) == 0 && refresh && scans == 0);
	assert(tidal_kept_albums_scan(root, rows, 40, NULL) == 1 && scans == 1);
	assert(tidal_kept_albums_snapshot(root, rows, 40, &refresh) == 1 && !refresh && scans == 1);
	assert(rows[0].track_count == 1 && !strcmp(rows[0].title, "Fixture album"));
	// exFAT can assign different inode numbers to the same directory after a remount.
	char cache[512], previous[512];
	assert(snprintf(cache, sizeof(cache), "%s/" TIDALCACHE_DIR, root) < (int)sizeof(cache));
	assert(snprintf(previous, sizeof(previous), "%s/" TIDALCACHE_DIR "-old", root) < (int)sizeof(previous));
	struct stat old, replacement;
	assert(stat(cache, &old) == 0 && rename(cache, previous) == 0 && mkdir(cache, 0700) == 0);
	struct timespec times[] = {old.st_atim, old.st_mtim};
	assert(utimensat(AT_FDCWD, cache, times, 0) == 0 && stat(cache, &replacement) == 0);
	assert(old.st_ino != replacement.st_ino);
	assert(tidal_kept_albums_snapshot(root, rows, 40, &refresh) == 1 && !refresh && scans == 1);
	assert(tidal_kept_albums_snapshot(other, rows, 40, &refresh) == 0 && refresh && scans == 1);
	char path[512];
	assert(snprintf(path, sizeof(path), "%s/" TIDALCACHE_DIR "/1.flac", root) < (int)sizeof(path));
	FILE *file = fopen(path, "w");
	assert(file && fclose(file) == 0);
	assert(tidal_kept_albums_snapshot(root, rows, 40, &refresh) == 1 && !refresh && scans == 1);
	assert(snprintf(path, sizeof(path), "%s/" TIDALCACHE_DIR "/1.keep", root) < (int)sizeof(path));
	file = fopen(path, "w");
	assert(file && fclose(file) == 0);
	assert(tidal_kept_albums_snapshot(root, rows, 40, &refresh) == 1 && refresh && scans == 1);
	assert(tidal_kept_albums_scan(root, rows, 40, NULL) == 1 && scans == 2 && rows[0].track_count == 2);
	assert(tidal_kept_albums_snapshot(root, rows, 40, &refresh) == 1 && !refresh && scans == 2);
	file = fopen(path, "w");
	assert(file && fputs("Fixture.mp3\n", file) >= 0 && fclose(file) == 0);
	assert(tidal_kept_albums_snapshot(root, rows, 40, &refresh) == 1 && refresh && scans == 2);
	assert(tidal_kept_albums_scan(root, rows, 40, NULL) == 1 && scans == 3);
	revision++;
	assert(tidal_kept_albums_scan(root, rows, 40, yield_now) == -1 && scans == 3);
	assert(tidal_kept_albums_snapshot(root, rows, 40, &refresh) == 1 && refresh && scans == 3 && rows[0].track_count == 3);
}

static void catalogue_snapshots(void) {
	abs_nav_key_t key = {.kind = 1, .card = 10, .library = "pods", .profile = "p1"};
	abs_episode_row_t row = {.episode_id = "original"};
	abs_nav_page_t saved = {.rows = &row, .count = 1, .more = true, .server = "fixture", .owner = "owner"}, copy;
	abs_nav_cache_put(&key, sizeof(row), &saved);
	strcpy(row.episode_id, "changed in caller");
	assert(abs_nav_cache_get(&key, sizeof(row), &copy));
	assert(copy.count == 1 && copy.more && !strcmp(copy.owner, "owner"));
	assert(!strcmp(((abs_episode_row_t *)copy.rows)->episode_id, "original"));
	free(copy.rows);
	key.card++;
	assert(!abs_nav_cache_get(&key, sizeof(row), &copy));
	key.card--;
	strcpy(key.profile, "p2");
	assert(!abs_nav_cache_get(&key, sizeof(row), &copy));
	abs_nav_cache_put(&key, sizeof(row), &(abs_nav_page_t){0});
	assert(abs_nav_cache_get(&key, sizeof(row), &copy) && !copy.count);
	free(copy.rows);
	abs_nav_cache_clear();
	assert(!abs_nav_cache_get(&key, sizeof(row), &copy));
}

int main(int argc, char **argv) {
	assert(argc == 3);
	retained_groups(argv[1], argv[2]);
	catalogue_snapshots();
	puts("Navigation caches: kept album reuse, card changes, and isolated catalogue snapshots passed.");
}
