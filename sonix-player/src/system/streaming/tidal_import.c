#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "tidal_import.h"
#include "tidal_disc.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "src/system/core/utils.h"
#include "src/system/library/library.h"
#include "tidalcache.h"
#include "tidalkeep.h"

// A year is not an album ID. Any contradictory ID vetoes the whole path.
static int edition(const char *relative, const char *album_id) {
	const char *last = strrchr(relative, '/');
	if (!last) return 0;
	int rank = 0;
	for (const char *s = relative; (s = strstr(s, " [")) && s < last; ) {
		s += 2;
		size_t len = strspn(s, "0123456789");
		if (!len || s[len] != ']') continue;
		if (len == 4 && (s[0] == '1' || s[0] == '2')) continue;
		if (strlen(album_id) != len || memcmp(s, album_id, len)) return -1;
		rank = 1;
	}
	return rank;
}

// Check all path components including Music, even for filename-based links.
bool tidal_import_safe_file(const char *candidate) {
	const char *root = tidalcache_music_dir();
	const char *tidal = strrchr(root, '/');
	if (!tidal || tidal == root) return false;
	size_t n = tidal - root;
	if (!candidate || strncmp(candidate, root, n) || candidate[n] != '/' ||
		strlen(candidate) >= 500 || strpbrk(candidate, "\r\n")) return false;
	char path[512];
	strcpy(path, candidate);
	struct stat st;
	const char *music = memrchr(root, '/', n);
	if (!music) return false;
	for (char *slash = path + (music - root); slash; slash = strchr(slash + 1, '/')) {
		if (slash[1] == '.' || slash[1] == '/' || !slash[1]) return false;
		*slash = '\0';
		bool dir = lstat(path, &st) == 0 && S_ISDIR(st.st_mode);
		*slash = '/';
		if (!dir) return false;
	}
	if (lstat(path, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0) return false;
	strcat(path, ".incompleto");
	return lstat(path, &st) != 0 && errno == ENOENT;
}

bool tidal_import_path(const char *indexed, const char *album_id, char path[512]) {
	const char *root = tidalcache_music_dir();
	const char *tidal = strrchr(root, '/');
	if (!tidal || tidal == root) return false;
	size_t n = tidal - root;
	if (!indexed || !album_id || strncasecmp(root, indexed, n) || indexed[n] != '/' || strlen(indexed) >= 500 ||
		!has_extension(indexed, ".flac")) return false;
	const char *relative = indexed + n + 1;
	if (edition(relative, album_id) < 0) return false;
	// Music may index the mount as /music on exFAT. Rebuild the prefix from
	// the cache root; never open a database path outside that directory.
	memcpy(path, root, n);
	strcpy(path + n, indexed + n);
	if (!tidal_import_safe_file(path)) return false;
	char extra[512];
	snprintf(extra, sizeof(extra), "%.499s.tags", path);
	struct stat st;
	return lstat(extra, &st) != 0 && errno == ENOENT;
}

static bool position_matches(const song_metadata_t *tags, const tidal_track_t *track) {
	return track->id > 0 &&
		track->album[0] && !strcasecmp(tags->album, track->album) &&
		track->track_number > 0 && tags->track_number == track->track_number &&
		(tags->disc_number ? tags->disc_number : 1) == (track->disc_number ? track->disc_number : 1);
}

bool tidal_import_matches(const song_metadata_t *tags, const tidal_track_t *track) {
	return tags->tidal_track_id == track->id && position_matches(tags, track);
}

bool tidal_import_consistent(const song_metadata_t *tags, const tidal_track_t *track) {
	if (tags->tidal_track_id) return tidal_import_matches(tags, track);
	return (!tags->album[0] || !strcasecmp(tags->album, track->album)) &&
		(!tags->title[0] || !strcasecmp(tags->title, track->title)) &&
		(!tags->artist[0] || !strcasecmp(tags->artist, track->artist)) &&
		(!tags->album_artist[0] || !track->album_artist[0] || !strcasecmp(tags->album_artist, track->album_artist)) &&
		(!tags->year || !track->release_year || tags->year == track->release_year);
}

typedef struct {
	char **paths;
	size_t count, capacity, bytes;
	bool failed;
} album_files_t;

// The Music callback runs under the database lock. Copy paths only, never
// open a file here. A common album title can occur under many artists.
static bool take_path(const char *name, const char *path, const char *artist, void *user) {
	(void)name;
	(void)artist;
	album_files_t *files = user;
	if (!path || !has_extension(path, ".flac") || strlen(path) >= 500) return true;
	size_t bytes = strlen(path) + 1;
	if (files->bytes + bytes > 512 * 1024) goto failed;
	if (files->count == files->capacity) {
		size_t capacity = files->capacity ? files->capacity * 2 : 32;
		char **paths = realloc(files->paths, capacity * sizeof(*paths));
		if (!paths) goto failed;
		files->paths = paths;
		files->capacity = capacity;
	}
	files->paths[files->count] = strdup(path);
	if (!files->paths[files->count]) goto failed;
	files->count++;
	files->bytes += bytes;
	return true;
failed:
	files->failed = true;
	return false;
}

// A position can corroborate an album without identifying the song there.
typedef enum { NO_MATCH, POSITION_ONLY, ALBUM_MATCH, EDITION_MATCH, ID_MATCH } evidence_t;

typedef struct {
	const char *indexed;
	file_identity_t file;
	evidence_t rank;
	bool tied, precise;
} candidate_t;

// Fold typography, not words or version labels. An ellipsis is three dots.
static void title_key(char *out, const char *in) {
	while (*in) {
		if (!strncmp(in, "’", 3) || !strncmp(in, "‘", 3)) {
			*out++ = '\'';
			in += 3;
		} else if (!strncmp(in, "‐", 3) || !strncmp(in, "‑", 3)) {
			*out++ = '-';
			in += 3;
		} else if (!strncmp(in, "…", 3)) {
			memcpy(out, "...", 3);
			out += 3;
			in += 3;
		} else {
			*out++ = *in++;
		}
	}
	*out = 0;
}

static bool title_matches(const char *local, const char *remote) {
	char a[sizeof(((song_metadata_t *)0)->title)], b[sizeof(((tidal_track_t *)0)->title)];
	title_key(a, local);
	title_key(b, remote);
	return !strcasecmp(a, b);
}

static bool performer_matches(const song_metadata_t *tags, const tidal_track_t *t) {
	if (!strcasecmp(tags->artist, t->artist)) return true;
	// The catalogue supplies the lead credit. Require both album credits to
	// confirm that lead before accepting extra performers in the local tag.
	size_t n = strlen(t->artist);
	if (!n || strcasecmp(tags->album_artist, t->artist) || strcasecmp(t->album_artist, t->artist) ||
		strncasecmp(tags->artist, t->artist, n)) return false;
	const char *tail = tags->artist + n;
	return ((!strncmp(tail, ", ", 2) || !strncmp(tail, "; ", 2)) && tail[2]) ||
		(!strncasecmp(tail, " feat. ", 7) && tail[7]);
}

// Track IDs survive renamed songs. Without one, require real tags, not a
// filename guess. A matching edition permits a partial or split album.
static evidence_t evidence(const song_metadata_t *tags, const tidal_track_t *t, const char *path, bool complete) {
	if (!position_matches(tags, t)) return NO_MATCH;
	if (tags->tidal_track_id) return tags->tidal_track_id == t->id ? ID_MATCH : NO_MATCH;
	if (t->album_id[0] < '1' || t->album_id[0] > '9' || t->album_id[strspn(t->album_id, "0123456789")] ||
		!t->title[0] || !tags->title[0] || !t->artist[0] || t->duration <= 2 || !performer_matches(tags, t) ||
		(tags->album_artist[0] && t->album_artist[0] && strcasecmp(tags->album_artist, t->album_artist))) return NO_MATCH;
	bool title = title_matches(tags->title, t->title);
	const char *root = tidalcache_music_dir();
	const char *base = strrchr(root, '/');
	if (base && edition(path + (base - root) + 1, t->album_id) == 1) return title ? EDITION_MATCH : NO_MATCH;
	if (!complete || tags->year <= 0 || tags->year != t->release_year) return NO_MATCH;
	return title ? ALBUM_MATCH : POSITION_ONLY;
}

// Treat CD1 and CD2 as one folder only when their numbers agree with the
// catalogue and the file tags. Never merge unrelated sibling directories.
static size_t album_prefix(const char *path, int disc) {
	const char *end = strrchr(path, '/');
	if (!end) return 0;
	const char *start = end;
	while (start > path && start[-1] != '/') start--;
	char folder[13];
	size_t len = end - start;
	if (len < sizeof(folder)) {
		memcpy(folder, start, len);
		folder[len] = 0;
		int number = linked_disc_folder(folder);
		if (number) return disc == number ? (size_t)(start - path) : 0;
	}
	return end - path + 1;
}

// When titles disagree, require matching bookends, at least eight distinct
// matches and at least 80% matching titles. Every position must have the
// same artist, release year and duration rounded to the catalogue second.
enum { MIN_TIMELINE_TRACKS = 10, MIN_DISTINCT_MATCHES = 8 };
static bool aligned_album(const candidate_t *best, const tidal_track_t *tracks, int n) {
	if (n < MIN_TIMELINE_TRACKS || best[0].rank != ALBUM_MATCH || best[n - 1].rank != ALBUM_MATCH) return false;
	int differences = 0, distinct = 0;
	for (int i = 0; i < n; i++) {
		if (!best[i].precise || tracks[i].release_year != tracks[0].release_year ||
			strcasecmp(tracks[i].artist, tracks[0].artist)) return false;
		if (best[i].rank == POSITION_ONLY) {
			differences++;
			if (differences > n / 5 || best[i - 1].rank == POSITION_ONLY) return false;
			continue;
		}
		bool unique = true;
		for (int j = 0; j < i; j++) {
			if (tracks[i].duration == tracks[j].duration || title_matches(tracks[i].title, tracks[j].title)) {
				unique = false;
				break;
			}
		}
		if (unique) distinct++;
	}
	return distinct >= MIN_DISTINCT_MATCHES;
}

static bool same_album(const candidate_t *best, const tidal_track_t *tracks, int n) {
	if (n < 2 || !best[0].indexed) return false;
	size_t prefix = album_prefix(best[0].indexed, 1);
	if (!prefix) return false;
	bool distinct = false, different_title = false;
	for (int i = 0; i < n; i++) {
		if (best[i].rank == POSITION_ONLY) different_title = true;
		const char *path = best[i].indexed;
		int disc = tracks[i].disc_number > 0 ? tracks[i].disc_number : 1;
		if (!path || best[i].tied || album_prefix(path, disc) != prefix || strncmp(path, best[0].indexed, prefix)) return false;
		char checked[512];
		if (!tidal_import_path(path, tracks[i].album_id, checked) || file_identity_changed(checked, &best[i].file)) return false;
		// A short or filtered catalogue page must not masquerade as an album.
		int previous = i && tracks[i-1].disc_number > 0 ? tracks[i-1].disc_number : 1;
		if ((!i && disc != 1) || disc < previous || disc > previous + 1 ||
			tracks[i].track_number != (i && previous == disc ? tracks[i-1].track_number + 1 : 1)) return false;
		if (!title_matches(tracks[i].title, tracks[0].title)) distinct = true;
		for (int j = 0; j < i; j++) {
			if (tracks[i].id == tracks[j].id || !strcasecmp(path, best[j].indexed) ||
				(tracks[i].track_number == tracks[j].track_number && tracks[i].disc_number == tracks[j].disc_number)) return false;
		}
	}
	return distinct && (!different_title || aligned_album(best, tracks, n));
}

bool tidal_import_page(const tidal_track_t *tracks, int count, unsigned token, int *linked, bool complete) {
	if (!linked) return false;
	if (!tracks || count <= 0 || !tracks[0].album[0] || !tidalkeep_import_active(token)) return true;
	bool missing = false;
	for (int j = 0; j < count; j++) {
		if (tracks[j].id > 0 && tracks[j].streamable && !tidalcache_is_kept(tracks[j].id)) { missing = true; break; }
	}
	if (!missing) return true;
	candidate_t *best = calloc(count, sizeof(*best));
	if (!best) return false;
	album_files_t files = {0};
	library_for_each(LIBRARY_LIST_TRACKS, LIBRARY_FILTER_ALBUM, tracks[0].album, take_path, &files);
	for (size_t i = 0; !files.failed && i < files.count && tidalkeep_import_active(token); i++) {
		char path[512];
		if (!tidal_import_path(files.paths[i], tracks[0].album_id, path)) continue;
		file_identity_t file;
		file_identity_read(path, &file);
		if (!file.exists) continue;
		song_metadata_t tags;
		metadata_read(path, &tags);
		for (int j = 0; j < count; j++) {
			const tidal_track_t *t = &tracks[j];
			if (!t->streamable || strcmp(t->album_id, tracks[0].album_id) || strcasecmp(t->album, tracks[0].album)) continue;
			evidence_t rank = evidence(&tags, t, path, complete);
			if (!rank || rank < best[j].rank || best[j].rank == ID_MATCH) continue;
			bool precise = rank <= ALBUM_MATCH && !strcasecmp(tags.artist, t->artist) &&
				!strcasecmp(tags.album_artist, t->artist) && !strcasecmp(t->album_artist, t->artist);
			if (rank == POSITION_ONLY && (!precise || count < MIN_TIMELINE_TRACKS)) continue;
			if (rank < ID_MATCH) {
				bool ambiguous = false;
				for (int k = 0; k < count; k++) {
					if (k != j && position_matches(&tags, &tracks[k])) ambiguous = true;
				}
				if (ambiguous) continue;
			}
			bool same_second = false;
			if (!tidalkeep_import_active(token) || !tidalcache_verify_import(path, t->duration, &same_second) ||
				file_identity_changed(path, &file)) break;
			if (rank == best[j].rank) best[j].tied = true;
			else best[j] = (candidate_t){.indexed = files.paths[i], .file = file, .rank = rank,
				.precise = precise && same_second};
		}
	}
	bool coherent = complete && !files.failed && tidalkeep_import_active(token) && same_album(best, tracks, count);
	for (int j = 0; !files.failed && j < count && tidalkeep_import_active(token); j++) {
		const tidal_track_t *t = &tracks[j];
		char path[512];
		if (best[j].rank < ALBUM_MATCH || best[j].tied || (best[j].rank == ALBUM_MATCH && !coherent) ||
			(token && tidalkeep_activity(t->id, NULL) != TIDALKEEP_IDLE) || tidalcache_is_kept(t->id) ||
			!tidal_import_path(best[j].indexed, t->album_id, path) || file_identity_changed(path, &best[j].file)) continue;
		int result = tidalkeep_publish_import(t, path, token);
		if (result < 0) files.failed = true;
		else *linked += result;
	}
	for (size_t i = 0; i < files.count; i++) free(files.paths[i]);
	free(files.paths);
	free(best);
	return !files.failed;
}

bool tidal_import_link(const tidal_track_t *tracks, int count, unsigned token, int *linked) {
	return tidal_import_page(tracks, count, token, linked, false);
}
