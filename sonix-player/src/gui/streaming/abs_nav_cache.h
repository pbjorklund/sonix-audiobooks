#ifndef ABS_NAV_CACHE_H
#define ABS_NAV_CACHE_H

#include "src/system/streaming/audiobookshelf.h"

typedef struct {
	int kind, page, order, filter;
	unsigned card;
	char profile[ABS_PROFILE_ID_MAX], library[ABS_ID_MAX], item[ABS_ID_MAX], search[ABS_NAME_MAX];
} abs_nav_key_t;

typedef struct {
	void *rows;
	int count;
	bool more;
	char server[ABS_SERVER_MAX], owner[ABS_ID_MAX];
} abs_nav_page_t;

// Callers serialize access. A successful get owns its own copy of rows.
bool abs_nav_cache_get(const abs_nav_key_t *key, size_t row_size, abs_nav_page_t *page);
void abs_nav_cache_put(const abs_nav_key_t *key, size_t row_size, const abs_nav_page_t *page);
void abs_nav_cache_clear(void);

#endif
