#ifndef SONIX_TIDAL_LINK_MATCH_H
#define SONIX_TIDAL_LINK_MATCH_H

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "tidal.h"
#include "src/system/library/metadata.h"

typedef struct {
	char stem[200], name[272];
	size_t title_at;
	int rank;
	bool tied;
} link_candidate_t;

static size_t without_live_suffix(const char *title, size_t len) {
	const char suffix[] = " (Live)";
	size_t n = sizeof(suffix) - 1;
	return len > n && !strncasecmp(title + len - n, suffix, n) ? len - n : len;
}

// Compare titles bytewise, ignoring ASCII case. Filename limits bound the work.
static bool similar_title(const char *a, size_t na, const char *b, size_t nb) {
	size_t shorter = na < nb ? na : nb;
	unsigned limit = shorter / 8;
	if (limit > 3) limit = 3;
	unsigned row[256];
	if (!limit || nb >= sizeof(row) / sizeof(row[0]) ||
		na > nb + limit || nb > na + limit) return false;
	for (size_t j = 0; j <= nb; j++) row[j] = j;
	for (size_t i = 1; i <= na; i++) {
		unsigned diagonal = row[0];
		unsigned best = row[0] = i;
		for (size_t j = 1; j <= nb; j++) {
			unsigned prev = row[j];
			unsigned edit = diagonal + (tolower((unsigned char)a[i - 1]) != tolower((unsigned char)b[j - 1]));
			if (prev + 1 < edit) edit = prev + 1;
			if (row[j - 1] + 1 < edit) edit = row[j - 1] + 1;
			row[j] = edit;
			if (edit < best) best = edit;
			diagonal = prev;
		}
		if (best > limit) return false;
	}
	return row[nb] <= limit;
}

static int track_match_rank(const tidal_track_t *track, const char *stem, size_t title_at, const char *name,
		size_t name_len, long existing_id, bool exact_edition) {
	if (existing_id) return existing_id == track->id ? 5 : 0;
	size_t len = strlen(stem);
	if (len == name_len && !strncasecmp(stem, name, len)) return 4;
	// Imported albums can use "01. Artist - Title". Only the separator may differ.
	size_t number = strspn(stem, "0123456789-");
	if (number && len == name_len + 1 && len > number + 3 && !strncmp(stem + number, " - ", 3) &&
		!memcmp(stem, name, number) && !memcmp(name + number, ". ", 2) &&
		!strncasecmp(stem + number + 3, name + number + 2, len - number - 3)) return 4;
	if (!exact_edition || len <= title_at || name_len <= title_at || strncasecmp(stem, name, title_at)) return 0;
	stem += title_at;
	name += title_at;
	len = without_live_suffix(stem, len - title_at);
	name_len = without_live_suffix(name, name_len - title_at);
	if (len == name_len && !strncasecmp(stem, name, len)) return 2;
	// Two fuzzy matches are ambiguous, even if one is closer.
	return similar_title(stem, len, name, name_len) ? 1 : 0;
}

static int linked_disc_folder(const char *name) {
	if (strlen(name) > 12) return 0;
	const char *number;
	if (!strncasecmp(name, "CD", 2)) number = name + 2;
	else if (!strncasecmp(name, "Disc", 4)) number = name + 4;
	else return 0;
	while (*number == ' ' || *number == '-') number++;
	if (*number < '0' || *number > '9') return 0;
	char *end;
	long disc = strtol(number, &end, 10);
	return !*end && disc >= 1 && disc <= 99 ? (int)disc : 0;
}

static bool linked_tags_match(const song_metadata_t *tags, const tidal_album_t *album,
	const tidal_track_t *track, int folder_disc) {
	int track_disc = track->disc_number > 0 ? track->disc_number : 1;
	int tag_disc = tags->disc_number > 0 ? tags->disc_number : folder_disc ? folder_disc : 1;
	return tags->track_number == track->track_number && tag_disc == track_disc &&
		!strcasecmp(tags->title, track->title) && !strcasecmp(tags->album, album->title) &&
		!strcasecmp(tags->artist, track->artist);
}

#endif
