#pragma once

#include "lvgl.h"
#include "src/system/streaming/abs_cover.h"
#include "src/system/streaming/audiobookshelf.h"

typedef struct {
	audiobookshelf_item_t items[2][ABS_HOME_PER_SHELF];
	char covers[2][ABS_HOME_PER_SHELF][ABS_COVER_PATH_MAX];
	int counts[2];
	char server[sizeof(((abs_auth_snapshot_t *)0)->server)];
} abs_book_home_t;

int abs_book_home_covers(abs_book_home_t *home, char missing[][ABS_ID_MAX]);
void abs_book_home_draw(lv_obj_t *content, const abs_book_home_t *home, lv_event_cb_t clicked);
