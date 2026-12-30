#include "abs_local_match.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "src/system/library/audiobookdb.h"

#define LOCAL_MATCH_WINDOW 8

static void normalized_name(const char *input, char *out, size_t size) {
	size_t written = 0;
	for (const unsigned char *p = (const unsigned char *)input; p && *p && written + 1 < size; p++) {
		if (*p >= 'A' && *p <= 'Z') out[written++] = (char)(*p - 'A' + 'a');
		else if ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9')) out[written++] = (char)*p;
	}
	out[written] = '\0';
}

static void normalized_book_title(const char *input, char *out, size_t size) {
	char title[ABS_NAME_MAX];
	snprintf(title, sizeof(title), "%s", input ? input : "");
	size_t len = strlen(title);
	while (len && isspace((unsigned char)title[len - 1])) title[--len] = '\0';

	const char *extensions[] = {".mp3", ".m4b", ".m4a", ".flac", ".ogg", ".opus", ".aac", ".wav"};
	for (size_t i = 0; i < sizeof(extensions) / sizeof(extensions[0]); i++) {
		size_t ext_len = strlen(extensions[i]);
		if (len > ext_len && strcasecmp(title + len - ext_len, extensions[i]) == 0) {
			title[len -= ext_len] = '\0';
			break;
		}
	}

	// Plex-style audiobook names commonly append a series marker and year to
	// the album title. They are useful in filenames but are not part of the
	// Audiobookshelf title used for matching.
	for (;;) {
		while (len && isspace((unsigned char)title[len - 1])) title[--len] = '\0';
		if (len >= 2 && title[len - 1] == ']') {
			char *open = strrchr(title, '[');
			if (open) {
				len = (size_t)(open - title);
				title[len] = '\0';
				continue;
			}
		}
		if (len >= 6 && title[len - 1] == ')') {
			char *open = strrchr(title, '(');
			if (open && strlen(open) == 6 && isdigit((unsigned char)open[1]) &&
				isdigit((unsigned char)open[2]) && isdigit((unsigned char)open[3]) &&
				isdigit((unsigned char)open[4])) {
				len = (size_t)(open - title);
				title[len] = '\0';
				continue;
			}
		}
		break;
	}
	normalized_name(title, out, size);
}

typedef struct {
	const audiobookshelf_item_t *remote;
	char path[1280];
	int matches;
} local_match_t;

typedef struct {
	char paths[LOCAL_MATCH_WINDOW][1280];
	int count;
} local_window_t;

static bool count_local_part(const char *path, const char *title, void *user);

static bool collect_local_row(const char *name, const char *path, void *user) {
	(void)name;
	local_window_t *window = user;
	if (window->count >= LOCAL_MATCH_WINDOW) return false;
	snprintf(window->paths[window->count++], sizeof(window->paths[0]), "%s", path);
	return true;
}

static void match_local_path(local_match_t *match, const char *path) {
	char title[ABS_NAME_MAX], author[ABS_NAME_MAX];
	char local_title[ABS_NAME_MAX], remote_title[ABS_NAME_MAX];
	char local_author[ABS_NAME_MAX], remote_author[ABS_NAME_MAX];
	if (!audiobookdb_book_info(path, title, sizeof(title), author, sizeof(author), NULL))
		return;
	normalized_book_title(title, local_title, sizeof(local_title));
	normalized_book_title(match->remote->title, remote_title, sizeof(remote_title));
	normalized_name(author, local_author, sizeof(local_author));
	normalized_name(match->remote->author, remote_author, sizeof(remote_author));
	bool title_matches = strcasecmp(title, match->remote->title) == 0 ||
		(strlen(local_title) >= 8 && strcmp(local_title, remote_title) == 0);
	if (!title_matches) return;
	if (author[0] && match->remote->author[0]) {
		bool author_matches = strcasecmp(author, match->remote->author) == 0 ||
			(strlen(local_author) >= 4 && (strcmp(local_author, remote_author) == 0 ||
			 strstr(remote_author, local_author) != NULL || strstr(local_author, remote_author) != NULL));
		if (!author_matches) return;
	}
	int part_count = 0;
	int parts = audiobookdb_is_folder_book(path)
		? audiobookdb_parts_for_each(path, count_local_part, &part_count)
		: 1;
	if (match->remote->tracks > 0 && parts != match->remote->tracks) return;
	match->matches++;
	if (match->matches == 1) snprintf(match->path, sizeof(match->path), "%s", path);
	else match->path[0] = '\0';
}

static bool count_local_part(const char *path, const char *title, void *user) {
	(void)path;
	(void)title;
	int *count = user;
	(*count)++;
	return true;
}

bool abs_unique_local_match(const audiobookshelf_item_t *remote, char *path, size_t size) {
	local_match_t match = {.remote = remote};
	audiobookdb_index_t *index = audiobookdb_index_open(AUDIOBOOK_LIST_ALL, "", AUDIOBOOK_ORDER_NAME, false);
	if (!index) return false;
	int count = audiobookdb_index_count(index);
	for (int offset = 0; offset < count; offset += LOCAL_MATCH_WINDOW) {
		local_window_t window = {0};
		audiobookdb_index_window(index, offset,
								 count - offset > LOCAL_MATCH_WINDOW ? LOCAL_MATCH_WINDOW : count - offset,
								 collect_local_row, &window);
		for (int i = 0; i < window.count; i++) match_local_path(&match, window.paths[i]);
	}
	audiobookdb_index_close(index);
	if (match.matches != 1 || !match.path[0]) return false;
	snprintf(path, size, "%s", match.path);
	return true;
}
