#include "abslist.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "src/gui/fonts/fonts.h"
#include "src/gui/shell/download_progress.h"
#include "src/gui/shell/theme.h"

// ---------------------------------------------------------------------------
// Row pool geometry.
//
// The canvas is a plain (non-flex) child of the page's scrolling container
// with the full data height, so the page scrolls normally. Every pool row is
// a card pinned to its data slot (index * pitch) inside the canvas: scrolling
// moves whole slots under the viewport exactly like a real list, and the
// scroll event re-binds the pool's texts one slot before a row fully leaves
// the viewport. The row widgets themselves never move while scrolling, and
// the tree never grows past the pool -- a 100-result search page costs the
// same twelve rows as a 40-item book page.
//
// One note label rides on the canvas for the loading/empty/error states.
// The renderer knows nothing about HTTP or ids: the owner refills rows by
// data index.
// ---------------------------------------------------------------------------

#define ABS_LIST_NOTE_SLOT ABS_LIST_ROW_POOL
#define ABS_LIST_BIND_BUF 256
// A note without rows still needs a place on the page: a zero-high canvas is
// clipped to nothing and the message would never be seen. When the note is
// up (empty, loading, error) the canvas keeps this much height.
#define ABS_LIST_NOTE_AREA 192

struct abs_list {
	lv_obj_t *canvas;
	lv_obj_t *rows[ABS_LIST_ROW_POOL];
	lv_obj_t *titles[ABS_LIST_ROW_POOL];
	lv_obj_t *subtitles[ABS_LIST_ROW_POOL];
	lv_obj_t *images[ABS_LIST_ROW_POOL];
	lv_obj_t *actions[ABS_LIST_ROW_POOL];
	lv_obj_t *rings[ABS_LIST_ROW_POOL];
	int row_index[ABS_LIST_ROW_POOL]; // the data row each pool row is showing
	int count;
	int row_height;
	int pitch;
	bool noted;
	bool two_line;
	abs_list_bind_cb bind;
	abs_list_click_cb click, action;
	int (*download_percent)(void *user, int index);
	void (*decorate)(void *user, int index, int slot, lv_obj_t *image, lv_obj_t *action);
	void *user;
};

static void abs_list_rebind(abs_list_t *list);

// The canvas is the full data height: the last slot's bottom edge is
// (count - 1) * pitch + row_height. With the note up the canvas keeps the
// note's standing height instead (§10.2: the empty page is a state of its
// own -- the message has to be visible, not clipped into nothing).
static int abs_list_canvas_height(const abs_list_t *list) {
	if (list->noted) return ABS_LIST_NOTE_AREA;
	if (list->count <= 0) return 0;
	return (list->count - 1) * list->pitch + list->row_height;
}

// Recomputes the visible window from the parent's scroll position and
// refills the pool from `first`: rows past the end of the data hide, every
// other row is re-bound in place at its slot.
static void bind_window(abs_list_t *list, bool scrolling) {
	lv_obj_t *parent = lv_obj_get_parent(list->canvas);
	int scroll_y = lv_obj_get_scroll_y(parent);
	int canvas_y = lv_obj_get_y(list->canvas);
	if (canvas_y > 0) scroll_y -= canvas_y;
	int top = scroll_y > 0 ? scroll_y / list->pitch : 0;
	// One row above the viewport top stays bound, so coverage never lags the
	// scroll by more than the row that is already leaving.
	int first = top > 0 ? top - 1 : 0;
	// Sub-row scroll events move the canvas, not its bound data. Explicit
	// refreshes still recheck download state even at the same offset.
	if (scrolling && list->row_index[0] == first) return;
	int window = ABS_LIST_ROW_POOL;
	if (first + window > list->count) window = list->count - first;
	if (window < 0) window = 0;

	for (int i = 0; i < ABS_LIST_ROW_POOL; i++) {
		lv_obj_t *row = list->rows[i];
		if (list->noted || i >= window) {
			lv_obj_set_hidden(row, true);
			download_progress_set(list->rings[i], DOWNLOAD_PROGRESS_HIDDEN);
			if (list->decorate) list->decorate(list->user, -1, i, list->images[i], list->actions[i]);
			continue;
		}
		int index = first + i;
		list->row_index[i] = index;
		lv_obj_set_y(row, index * list->pitch);
		lv_obj_set_hidden(row, false);
		if (list->bind) {
			char title[ABS_LIST_BIND_BUF] = "", subtitle[ABS_LIST_BIND_BUF] = "";
			list->bind(list->user, index, title, sizeof(title), subtitle, sizeof(subtitle));
			lv_obj_t *title_label = list->titles[i], *subtitle_label = list->subtitles[i];
			if (strcmp(lv_label_get_text(title_label), title)) lv_label_set_text(title_label, title);
			if (strcmp(lv_label_get_text(subtitle_label), subtitle)) lv_label_set_text(subtitle_label, subtitle);
			lv_obj_set_hidden(subtitle_label, !subtitle[0]);
		}
		if (list->decorate) list->decorate(list->user, index, i, list->images[i], list->actions[i]);
		if (list->download_percent) download_progress_set(list->rings[i], list->download_percent(list->user, index));
	}
	// The note shares the canvas and the scroll: on top of the rows when
	// shown, out of the way (and hidden) when not.
	lv_obj_t *note = lv_obj_get_child(list->canvas, ABS_LIST_NOTE_SLOT);
	if (note) {
		lv_obj_set_y(note, 24);
		if (list->noted) lv_obj_set_hidden(note, false);
		else lv_obj_set_hidden(note, true);
	}
}

static void abs_list_rebind(abs_list_t *list) { bind_window(list, false); }

static void scroll_cb(lv_event_t *e) {
	bind_window(lv_event_get_user_data(e), true);
}

static void row_clicked_cb(lv_event_t *e) {
	abs_list_t *list = (abs_list_t *)lv_event_get_user_data(e);
	lv_obj_t *row = lv_event_get_current_target(e);
	if (!list || list->noted) return;
	// The tap belongs to the row that carries the event; its bound data index
	// is current by construction (rebinding is synchronous with scrolling).
	for (int i = 0; i < ABS_LIST_ROW_POOL; i++) {
		if (list->rows[i] != row) continue;
		int index = list->row_index[i];
		if (index < 0 || index >= list->count) return;
		if (list->click) list->click(list->user, index, row);
		return;
	}
}

// One pooled row: the streaming pages' card row, title over a dim subtitle.
// Two-line shape for 112-high item cards; single centred line for the
// settingsrow-height group rows.
static void action_clicked_cb(lv_event_t *e) {
	abs_list_t *list = lv_event_get_user_data(e);
	lv_obj_t *action = lv_event_get_current_target(e);
	for (int i = 0; i < ABS_LIST_ROW_POOL; i++) {
		if (list->actions[i] != action || lv_obj_is_hidden(list->rows[i])) continue;
		if (list->action) list->action(list->user, list->row_index[i], action);
		return;
	}
}

static lv_obj_t *make_row(abs_list_t *list, int slot) {
	lv_obj_t *row = lv_btn_create(list->canvas);
	lv_obj_set_size(row, lv_pct(100), list->row_height);
	lv_obj_add_style(row, &theme_style_card, 0);
	lv_obj_add_style(row, &theme_style_card_pressed, LV_STATE_PRESSED);
	lv_obj_set_style_radius(row, 12, 0);
	lv_obj_set_style_border_width(row, 0, 0);
	lv_obj_set_style_shadow_width(row, 0, 0);
	lv_obj_set_style_pad_hor(row, 20, 0);
	lv_obj_set_style_pad_ver(row, 10, 0);
	lv_obj_set_style_pad_row(row, 2, 0);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
	lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
	lv_obj_set_event_bubble(row, true);
	lv_obj_set_hidden(row, true);
	lv_obj_add_event_cb(row, row_clicked_cb, LV_EVENT_CLICKED, list);

	lv_obj_t *text = row;
	if (list->decorate) {
		lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
		lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
		lv_obj_set_style_pad_hor(row, 12, 0);
		lv_obj_set_style_pad_column(row, 12, 0);
		lv_obj_t *image = list->images[slot] = lv_image_create(row);
		lv_obj_set_size(image, 64, 64);
		lv_image_set_inner_align(image, LV_IMAGE_ALIGN_CENTER);
		lv_obj_add_style(image, &theme_style_icon, 0);
		lv_obj_set_event_bubble(image, true);
		lv_obj_set_clickable(image, false);
		text = lv_obj_create(row);
		lv_obj_remove_style_all(text);
		lv_obj_set_clickable(text, false);
		lv_obj_set_scrollable(text, false);
		lv_obj_set_flex_grow(text, 1);
		lv_obj_set_height(text, lv_pct(100));
		lv_obj_set_flex_flow(text, LV_FLEX_FLOW_COLUMN);
		lv_obj_set_flex_align(text, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
		lv_obj_set_event_bubble(text, true);
	}
	lv_obj_t *title = list->titles[slot] = lv_label_create(text);
	lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
	lv_obj_set_width(title, lv_pct(100));
	lv_obj_add_style(title, &theme_style_text, 0);
	int interior = list->row_height - 2 * 10; // pad_ver 10, top and bottom
	// The subtitle's line height first: the two-line shape's title ceiling has
	// to leave room for it and the 2 px flex gap, even though this label is
	// only bound (and made visible) per row.
	int subtitle_height = lv_font_get_line_height(&font_ui_18);
	if (list->two_line) {
		lv_obj_set_style_text_font(title, &font_ui_22, 0);
		// The row pitch is caller-fixed while these heights follow the fonts,
		// which re-point globally in large-text mode: the raw two-line ceiling
		// (2 x line height) can spill the card there. Capping it at what the
		// pitch actually holds is a no-op at normal text and keeps the large
		// text inside the row -- LV_LABEL_LONG_DOT cuts the title, never the
		// subtitle or the card.
		int title_ceiling = 2 * lv_font_get_line_height(&font_ui_22);
		int card_hold = interior - subtitle_height - 2; // minus the pad_row gap
		if (title_ceiling > card_hold) title_ceiling = card_hold;
		lv_obj_set_style_max_height(title, title_ceiling, 0);
	} else {
		lv_obj_set_style_text_font(title, &font_ui_20, 0);
	}
	lv_obj_set_event_bubble(title, true);

	lv_obj_t *subtitle = list->subtitles[slot] = lv_label_create(text);
	lv_label_set_long_mode(subtitle, LV_LABEL_LONG_DOT);
	lv_obj_set_width(subtitle, lv_pct(100));
	lv_obj_add_style(subtitle, &theme_style_text_dim, 0);
	if (list->two_line) {
		lv_obj_set_height(subtitle, subtitle_height);
		lv_obj_set_style_text_font(subtitle, &font_ui_18, 0);
	} else {
		lv_obj_set_height(subtitle, 0); // collapses; the line stays centred
		lv_obj_set_style_text_font(subtitle, &font_ui_20, 0);
	}
	lv_obj_set_event_bubble(subtitle, true);
	lv_obj_set_hidden(subtitle, true);
	if (list->decorate) {
		lv_obj_t *action = list->actions[slot] = lv_btn_create(row);
		lv_obj_remove_style_all(action);
		lv_obj_set_size(action, 52, 60);
		lv_obj_set_event_bubble(action, false);
		lv_obj_add_event_cb(action, action_clicked_cb, LV_EVENT_CLICKED, list);
		lv_obj_t *icon = lv_image_create(action);
		lv_obj_add_style(icon, &theme_style_icon, 0);
		lv_obj_center(icon);
		lv_obj_set_hidden(action, true);
	}
	if (list->download_percent) {
		lv_obj_set_width(title, lv_pct(87));
		lv_obj_set_width(subtitle, lv_pct(87));
		lv_obj_t *ring = list->rings[slot] = download_progress_create(row, 32);
		lv_obj_set_ignore_layout(ring, true);
		lv_obj_align(ring, LV_ALIGN_RIGHT_MID, 0, 0);
	}
	return row;
}

// The page's content container is cleaned on every redraw; the canvas delete
// event is where the instance memory and the parent scroll binding both go.
static void canvas_delete_cb(lv_event_t *e) {
	abs_list_t *list = (abs_list_t *)lv_event_get_user_data(e);
	if (!list) return;
	lv_obj_remove_event_cb_with_user_data(lv_obj_get_parent(list->canvas), scroll_cb, list);
	free(list);
}

abs_list_t *abs_list_create(const abs_list_config_t *cfg) {
	if (!cfg || !cfg->parent || cfg->row_height <= 0) return NULL;
	abs_list_t *list = calloc(1, sizeof(*list));
	if (!list) return NULL;
	list->row_height = cfg->row_height;
	list->pitch = list->row_height + (cfg->row_gap > 0 ? cfg->row_gap : 0);
	list->two_line = list->row_height >= 112;
	list->bind = cfg->bind;
	list->click = cfg->click;
	list->user = cfg->user;
	list->decorate = cfg->decorate;
	list->action = cfg->action;
	list->download_percent = cfg->download_percent;

	list->canvas = lv_obj_create(cfg->parent);
	// A plain spacer, not a themed card: every default style goes first so the
	// explicit sizes below are not stripped again.
	lv_obj_remove_style_all(list->canvas);
	lv_obj_set_width(list->canvas, lv_pct(100));
	lv_obj_set_height(list->canvas, 0); // sized by abs_list_set_count()
	lv_obj_set_style_pad_all(list->canvas, 0, 0);
	lv_obj_set_scrollable(list->canvas, false);
	lv_obj_set_event_bubble(list->canvas, true);

	for (int i = 0; i < ABS_LIST_ROW_POOL; i++) list->rows[i] = make_row(list, i);
	lv_obj_t *note = lv_label_create(list->canvas);
	lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(note, lv_pct(100));
	lv_label_set_text(note, "");
	lv_obj_set_style_text_align(note, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(note, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(note, &font_ui_22, 0);
	lv_obj_set_style_pad_ver(note, 22, 0);
	lv_obj_set_style_pad_hor(note, 8, 0);
	lv_obj_set_y(note, 24);
	lv_obj_set_hidden(note, true);
	lv_obj_move_to_index(note, ABS_LIST_NOTE_SLOT);

	// Unload cleanup without a leak: when the host page's content container
	// is cleaned (or abs_list_destroy runs), the canvas dies and frees the
	// instance after detaching the scroll binding.
	lv_obj_add_event_cb(list->canvas, canvas_delete_cb, LV_EVENT_DELETE, list);
	lv_obj_add_event_cb(cfg->parent, scroll_cb, LV_EVENT_SCROLL, list);
	return list;
}

void abs_list_destroy(abs_list_t *list) {
	if (!list) return;
	// Removing the canvas also runs the DELETE callback, which detaches the
	// scroll binding and frees the instance.
	lv_obj_delete(list->canvas);
}

void abs_list_set_count(abs_list_t *list, int count) {
	if (!list || count < 0) return;
	list->count = count;
	lv_obj_set_height(list->canvas, abs_list_canvas_height(list));
	if (!list->noted) abs_list_rebind(list);
}

void abs_list_refresh(abs_list_t *list) {
	if (list) abs_list_rebind(list);
}

void abs_list_note(abs_list_t *list, const char *text) {
	if (!list) return;
	list->noted = text && text[0];
	lv_obj_set_height(list->canvas, abs_list_canvas_height(list));
	lv_obj_t *note = lv_obj_get_child(list->canvas, ABS_LIST_NOTE_SLOT);
	if (note) lv_label_set_text(note, list->noted ? text : "");
	abs_list_rebind(list);
}

void abs_list_scroll_top(abs_list_t *list) {
	if (!list) return;
	lv_obj_scroll_to_y(lv_obj_get_parent(list->canvas), 0, LV_ANIM_OFF);
	abs_list_rebind(list);
}
