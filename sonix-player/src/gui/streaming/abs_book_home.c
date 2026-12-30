#include "abs_book_home.h"

#include <stdlib.h>
#include <string.h>

#include "src/gui/nowplaying/cover.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/theme.h"

int abs_book_home_covers(abs_book_home_t *home, char missing[][ABS_ID_MAX]) {
	int count = 0;
	for (int row = 0; row < 2; row++) {
		for (int i = 0; i < home->counts[row]; i++) {
			const audiobookshelf_item_t *item = &home->items[row][i];
			if (!item->cover[0] || abs_cover_cached_shelf(home->server, item->id,
				home->covers[row][i], ABS_COVER_PATH_MAX)) continue;
			if (missing && count < ABS_COVER_FILES_MAX) strcpy(missing[count++], item->id);
		}
	}
	return count;
}

static void home_cover_delete(lv_event_t *e) {
	cover_image_t *image = lv_event_get_user_data(e);
	cover_free(image);
	free(image);
}

void abs_book_home_draw(lv_obj_t *content, const abs_book_home_t *home, lv_event_cb_t clicked) {
	if (!home) return;
	const char *names[] = {"podcast_continue_listening", "Next up in series"};
	for (int row = 0; row < 2; row++) {
		if (!home->counts[row]) continue;
		settingsrow_heading(content, names[row]);
		lv_obj_t *strip = lv_obj_create(content);
		lv_obj_set_size(strip, lv_pct(100), 126);
		lv_obj_set_style_bg_opa(strip, LV_OPA_TRANSP, 0);
		lv_obj_set_style_border_width(strip, 0, 0);
		lv_obj_set_style_pad_all(strip, 0, 0);
		lv_obj_set_style_pad_column(strip, 10, 0);
		lv_obj_set_flex_flow(strip, LV_FLEX_FLOW_ROW);
		lv_obj_set_scroll_dir(strip, LV_DIR_HOR);
		for (int i = 0; i < home->counts[row]; i++) {
			lv_obj_t *card = lv_btn_create(strip);
			lv_obj_set_size(card, 126, 126);
			lv_obj_add_style(card, &theme_style_card, 0);
			lv_obj_set_style_shadow_width(card, 0, 0);
			lv_obj_set_style_border_width(card, 0, 0);
			lv_obj_set_style_pad_all(card, 0, 0);
			lv_obj_add_event_cb(card, clicked, LV_EVENT_CLICKED, (void *)(intptr_t)(row * ABS_HOME_PER_SHELF + i));
			cover_image_t *image = home->covers[row][i][0] ? calloc(1, sizeof(*image)) : NULL;
			if (image && cover_load_image_file(home->covers[row][i], 126, 126, COVER_FIT_CONTAIN, image)) {
				lv_obj_t *pic = lv_image_create(card);
				lv_image_set_src(pic, &image->dsc);
				lv_obj_set_style_bg_opa(card, LV_OPA_TRANSP, 0);
				lv_obj_center(pic);
				lv_obj_add_event_cb(pic, home_cover_delete, LV_EVENT_DELETE, image);
			} else {
				free(image);
				lv_obj_t *fallback = lv_image_create(card);
				lv_image_set_src(fallback, &icon_menu_audiobook_continue);
				lv_obj_add_style(fallback, &theme_style_icon, 0);
				lv_obj_center(fallback);
			}
		}
	}
}
