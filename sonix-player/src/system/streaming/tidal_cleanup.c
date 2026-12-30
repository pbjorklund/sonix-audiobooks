#include "tidal_cleanup.h"
#include "tidal_kept_rows.h"
#include "tidalkeep.h"
#include "tidalsaved.h"
#include "src/system/audio/audio.h"

#include <stdlib.h>
#include <string.h>

// Album IDs must round-trip on the 32-bit R1. Never interpret a missing
// field, overflow or a partially parsed page as evidence of removal.
static long number(const char *s, int len) {
	if (len < 1 || len > 10 || (len > 1 && *s == '0')) return -1;
	long n = 0;
	for (int i = 0; i < len; i++) {
		int digit = s[i] - '0';
		if (digit < 0 || digit > 9 || n > (2147483646L - digit) / 10) return -1;
		n = n * 10 + digit;
	}
	return n;
}

static long field(const json_doc_t *doc, int obj, const char *key) {
	int i = json_get(doc, obj, key);
	if (i < 0) return -1;
	const json_tok_t *t = &doc->toks[i];
	return number(doc->text + t->start, t->end - t->start);
}

int tidal_cleanup_page(const json_doc_t *doc, tidal_favourites_t *set, int offset, int limit) {
	int root = json_root(doc), items = json_get(doc, root, "items");
	long total = field(doc, root, "totalNumberOfItems");
	if (items < 0 || doc->toks[items].type != JSON_ARRAY || total < offset || total > TIDAL_CLEANUP_LIMIT ||
		offset != set->count || (offset && total != set->total)) return -1;
	if (json_get(doc, root, "offset") >= 0 && field(doc, root, "offset") != offset) return -1;
	int n = json_len(doc, items);
	if (n != (total - offset < limit ? total - offset : limit)) return -1;
	for (int i = 0; i < n; i++) {
		int entry = json_at(doc, items, i), item = json_get(doc, entry, "item");
		long id = field(doc, item >= 0 ? item : entry, "id");
		if (id <= 0) return -1;
		set->ids[offset + i] = id;
	}
	set->count += n;
	set->total = (int)total;
	return n;
}

static int compare_id(const void *a, const void *b) {
	long x = *(const long *)a, y = *(const long *)b;
	return (x > y) - (x < y);
}

static bool fetch_all(tidal_favourites_t *set) {
	do {
		if (tidal_cleanup_fetch(set) < 0) return false;
	} while (set->count < set->total);
	qsort(set->ids, set->count, sizeof(long), compare_id);
	for (int i = 1; i < set->count; i++) if (set->ids[i] == set->ids[i - 1]) return false;
	return true;
}

typedef struct {
	char scope[96];
	unsigned revision;
	int count;
	struct { long track, album; } files[TIDAL_CLEANUP_LIMIT];
} cleanup_plan_t;

static bool same_account(const char *scope) {
	char current[96];
	tidal_collection_scope(current, sizeof(current));
	return *scope && !strcmp(current, scope);
}

static bool collect(const char *root, cleanup_plan_t *plan) {
	tidal_collection_scope(plan->scope, sizeof(plan->scope));
	plan->revision = tidalcache_kept_revision();
	if (!*plan->scope || !tidalcache_ready() || tidalkeep_state().active) return false;
	kept_entry_t *rows = NULL;
	int n = tidal_scan_rows(&rows, NULL);
	if (n < 0) return false;
	long *albums = calloc(n + 1, sizeof(long));
	bool *seen = calloc(n + 1, sizeof(bool));
	tidal_favourites_t *set = calloc(1, sizeof(*set));
	bool ok = albums && seen && set && fetch_all(set) && same_account(plan->scope);
	for (int i = 0; ok && i < n; i++) {
		if (rows[i].imported || rows[i].playlist_only) continue;
		albums[i] = number(rows[i].album_id, strlen(rows[i].album_id));
	}
	if (ok) ok = tidalsaved_favourite_history(root, plan->scope, set->ids, set->count, albums, seen, n);
	for (int i = 0; ok && i < n; i++) {
		if (albums[i] <= 0 || !seen[i] || bsearch(&albums[i], set->ids, set->count, sizeof(long), compare_id)) continue;
		if (plan->count == TIDAL_CLEANUP_LIMIT) { ok = false; break; }
		plan->files[plan->count].track = rows[i].id;
		plan->files[plan->count++].album = albums[i];
	}
	free(set);
	free(seen);
	free(albums);
	free(rows);
	return ok && plan->revision == tidalcache_kept_revision() && same_account(plan->scope);
}

int tidal_cleanup_run(const char *root, bool confirmed) {
	static cleanup_plan_t preview;
	if (!confirmed) {
		memset(&preview, 0, sizeof(preview));
		if (collect(root, &preview)) return preview.count;
		preview.count = 0;
		return -1;
	}
	int count = preview.count;
	preview.count = 0;
	if (!count || !same_account(preview.scope) || preview.revision != tidalcache_kept_revision()) return -1;
	cleanup_plan_t *now = calloc(1, sizeof(*now));
	bool ok = now && collect(root, now) && now->count == count && !strcmp(now->scope, preview.scope) &&
		now->revision == preview.revision && !memcmp(now->files, preview.files, count * sizeof(*now->files));
	free(now);
	if (!ok) return -1;
	for (int i = 0; i < count; i++) {
		if (audio_get_status() != AUDIO_STATUS_STOPPED || tidalkeep_state().active || !same_account(preview.scope) ||
			tidalcache_kept_revision() != preview.revision + (unsigned)i ||
			!tidalcache_remove_unfavourited(preview.files[i].track, preview.files[i].album)) return -1;
	}
	return count;
}
