#pragma once

#include "lvgl.h"
#include "src/system/streaming/abs_cover.h"
#include "src/system/streaming/audiobookshelf.h"

typedef struct {
	audiobookshelf_item_t items[2][ABS_HOME_PER_SHELF];
	char covers[2][ABS_HOME_PER_SHELF][ABS_COVER_PATH_MAX];
	int counts[2];
} abs_book_home_t;

void abs_book_home_draw(lv_obj_t *content, const abs_book_home_t *home, lv_event_cb_t clicked);
