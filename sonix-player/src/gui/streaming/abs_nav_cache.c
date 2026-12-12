#include "abs_nav_cache.h"

#include <stdlib.h>
#include <string.h>

#define CACHE_SLOTS 4
#define CACHE_BYTES (640u * 1024u)

static struct {
	abs_nav_key_t key;
	abs_nav_page_t page;
	size_t bytes, row_size;
	unsigned touched;
} slots[CACHE_SLOTS];
static unsigned touch_serial;
static size_t used;

static bool matches(const abs_nav_key_t *x, const abs_nav_key_t *y) {
	return x->kind == y->kind && x->page == y->page && x->order == y->order && x->filter == y->filter &&
		x->card == y->card && !strcmp(x->profile, y->profile) && !strcmp(x->library, y->library) &&
		!strcmp(x->item, y->item) && !strcmp(x->search, y->search);
}

static void clear(int i) {
	free(slots[i].page.rows);
	used -= slots[i].bytes;
	slots[i].page.rows = NULL;
	slots[i].bytes = slots[i].touched = 0;
}

static int find(const abs_nav_key_t *key) {
	for (int i = 0; i < CACHE_SLOTS; i++)
		if (slots[i].page.rows && matches(key, &slots[i].key)) return i;
	return -1;
}

static int oldest(void) {
	int i = 0;
	for (int j = 1; j < CACHE_SLOTS; j++) if (slots[j].touched < slots[i].touched) i = j;
	return i;
}

static void *copy_rows(const void *source, size_t bytes) {
	void *copy = malloc(bytes ? bytes : 1);
	if (copy && bytes) memcpy(copy, source, bytes);
	return copy;
}

bool abs_nav_cache_get(const abs_nav_key_t *key, size_t row_size, abs_nav_page_t *page) {
	int i = find(key);
	if (i < 0 || slots[i].row_size != row_size) return false;
	void *rows = copy_rows(slots[i].page.rows, slots[i].bytes);
	if (!rows) return false;
	*page = slots[i].page;
	page->rows = rows;
	slots[i].touched = ++touch_serial;
	return true;
}

void abs_nav_cache_put(const abs_nav_key_t *key, size_t row_size, const abs_nav_page_t *page) {
	if (!row_size || page->count < 0 || (size_t)page->count > CACHE_BYTES / row_size || (page->count && !page->rows)) return;
	size_t bytes = (size_t)page->count * row_size;
	void *rows = copy_rows(page->rows, bytes);
	if (!rows) return;
	int i = find(key);
	if (i < 0) i = oldest();
	clear(i);
	while (used + bytes > CACHE_BYTES) {
		// Empty slots sort first; find the oldest occupied slot for eviction.
		int victim = -1;
		for (int j = 0; j < CACHE_SLOTS; j++)
			if (slots[j].page.rows && (victim < 0 || slots[j].touched < slots[victim].touched)) victim = j;
		clear(victim);
	}
	slots[i].key = *key;
	slots[i].page = *page;
	slots[i].page.rows = rows;
	slots[i].bytes = bytes;
	slots[i].row_size = row_size;
	slots[i].touched = ++touch_serial;
	used += bytes;
}

void abs_nav_cache_clear(void) {
	for (int i = 0; i < CACHE_SLOTS; i++) clear(i);
}
