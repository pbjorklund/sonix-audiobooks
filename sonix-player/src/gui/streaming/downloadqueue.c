#include "downloadqueue.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "abslist.h"
#include "audiobookshelfqueue.h"
#include "podcastpage.h"
#include "tidalpage.h"
#include "src/gui/fonts/fonts.h"
#include "src/gui/nowplaying/player.h"
#include "src/gui/shell/confirm.h"
#include "src/gui/shell/download_progress.h"
#include "src/gui/shell/popover.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "src/system/core/lang.h"
#include "src/system/device/system.h"
#include "src/system/net/network_ready.h"
#include "src/system/streaming/tidal_album_download.h"
#include "src/system/streaming/tidalcache.h"
#include "src/system/streaming/tidalkeep.h"

// Only explicit offline transfers belong here, not playback buffers. Show the
// active item of each app before any backlog, even with thousands of entries.
typedef enum { ALL, TIDAL, SHELF, FEEDS, SOURCES } source_t;
typedef struct {
	source_t source;
	int index, percent;
	unsigned ticket;
	long long id;
	abs_download_state_t state;
} row_t;

lv_obj_t *downloadqueue_screen;
static lv_obj_t *pills[SOURCES], *quality_row, *quality_value, *album_row, *controls, *pause_btn, *cancel_btn;
static lv_obj_t *notice, *storage;
static lv_timer_t *timer;
static abs_list_t *list;
static source_t filter;
static int counts[SOURCES], active[SOURCES], tidal_percent, feed_percent;
static bool online, shelf_available;
static unsigned feed_revision;
static abs_transfer_view_t shelf;
static tidalkeep_state_t tidal;
static row_t visible[ABS_LIST_ROW_POOL], selection;
static char album_report[512];
#ifdef HOST_BUILD
static const char *card_root;
#endif

static void refresh(bool force);

static row_t locate(int index) {
	for (int pass = 0; pass < 2; pass++) {
		for (source_t app = TIDAL; app < SOURCES; app++) {
			if (filter && app != filter) continue;
			int first = pass ? active[app] : 0;
			int n = pass ? counts[app] - first : active[app];
			if (index < n) return (row_t){.source = app, .index = first + index, .percent = DOWNLOAD_PROGRESS_HIDDEN};
			index -= n;
		}
	}
	return (row_t){.percent = DOWNLOAD_PROGRESS_HIDDEN};
}

static void bind_transfer(void *unused, int index, char *title, size_t size, char *subtitle, size_t subsize) {
	(void)unused;
	row_t *row = &visible[index % ABS_LIST_ROW_POOL];
	*row = locate(index);
	int i = row->index;
	bool downloading = i < active[row->source];
	const char *app = "", *state = tr("abs_queue_queued"), *quality = "";
	if (row->source == TIDAL) {
		tidalkeep_row_t item;
		if (!tidalkeep_row(tidal.revision, i, &item)) return;
		row->ticket = item.ticket;
		app = "TIDAL";
		quality = tr(tidal_quality_labels[item.quality]);
		snprintf(title, size, "%s", item.title);
		if (item.finishing) {
			state = tr("abs_queue_finalizing");
			row->ticket = 0;
		} else if (i >= active[TIDAL] + tidal.pending) {
			row->state = ABS_DL_FAILED;
			state = tr("abs_queue_failed");
		} else if (downloading) {
			state = tidal_percent >= 0 ? "" : tr("abs_queue_downloading");
			row->percent = tidal_percent;
		} else if (tidal.paused) state = tr("abs_queue_paused");
		else if (!online) state = tr("abs_queue_waiting_network");
	} else if (row->source == SHELF) {
		abs_download_job_t job;
		if (!abs_download_transfer_row(&shelf, i, &job)) return;
		row->ticket = shelf.card;
		row->id = job.id;
		row->state = job.state;
		row->percent = audiobookshelfqueue_percent(&job);
		snprintf(title, size, "%s", job.title);
		app = !strcmp(job.kind, ABS_DL_KIND_BOOK) ? tr("abs_book_downloads") : tr("abs_podcast_downloads");
		state = audiobookshelfqueue_state(!online && job.state == ABS_DL_QUEUED ? ABS_DL_WAITING_NETWORK : job.state);
	} else if (row->source == FEEDS) {
		const char *name = podcastpage_download_title(feed_revision, i);
		if (!name) return;
		row->ticket = feed_revision;
		snprintf(title, size, "%s", name);
		app = tr("podcasts");
		if (downloading) {
			state = tr("abs_queue_downloading");
			row->percent = feed_percent;
		}
	} else return;
	if (!title[0]) snprintf(title, size, "%s", tr("audiobookshelf_queue_untitled"));
	char progress[16] = "";
	if (row->percent >= 0) snprintf(progress, sizeof(progress), "%d%% · ", row->percent);
	snprintf(subtitle, subsize, "%s%s%s · %s%s%s", progress, row->source == SHELF ? "ABS · " : "", app,
		state, state[0] && quality[0] ? " · " : "", quality);
}

static int percent(void *unused, int index) {
	(void)unused;
	return visible[index % ABS_LIST_ROW_POOL].percent;
}

static void cancel_item(void *unused) {
	(void)unused;
	if (selection.source == TIDAL) tidalkeep_cancel(selection.ticket);
	else if (selection.source == FEEDS) podcastpage_cancel_download(selection.ticket, selection.index, false);
	refresh(true);
}

static void cancel_feed(void *unused) {
	(void)unused;
	podcastpage_cancel_download(selection.ticket, selection.index, true);
}

static void retry(void *unused) {
	(void)unused;
	tidalkeep_retry_failed();
	refresh(true);
}

static void clicked(void *unused, int index, lv_obj_t *anchor) {
	(void)unused;
	if (switcher_back_drag_active() || player_sheet_drag_active()) return;
	selection = visible[index % ABS_LIST_ROW_POOL];
	if (!selection.ticket) return;
	if (selection.source == SHELF) {
		audiobookshelfqueue_actions(anchor, selection.id, selection.state, selection.ticket);
		return;
	}
	popover_item_t items[2] = {{.label = "audiobookshelf_queue_cancel", .action = cancel_item}};
	int n = 1;
	if (selection.source == TIDAL && selection.state == ABS_DL_FAILED)
		items[n++] = (popover_item_t){.label = "tidal_retry_failed_downloads", .action = retry};
	if (selection.source == FEEDS && counts[FEEDS] > 1)
		items[n++] = (popover_item_t){.label = "abs_podcast_clear_queue", .action = cancel_feed};
	popover_show(anchor, items, n);
}

static void change_quality(void *value) {
	if (!tidalkeep_set_quality((int)(intptr_t)value)) toast_error("download_failed");
	refresh(true);
}

static void quality_clicked(lv_event_t *e) {
	popover_item_t items[4];
	int selected = tidalkeep_quality();
	for (int i = 0; i < 4; i++) items[i] = (popover_item_t){.label = tidal_quality_labels[i],
		.action = change_quality, .user = (void *)(intptr_t)i, .checked = selected == i};
	popover_show(lv_event_get_current_target(e), items, 4);
}

static void pause_clicked(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active() || player_sheet_drag_active()) return;
	tidalkeep_pause(!tidalkeep_state().paused);
	refresh(true);
}

static void cancel_confirmed(void *unused) {
	(void)unused;
	tidalkeep_cancel_all();
	album_report[0] = 0;
	refresh(true);
}

static void cancel_clicked(lv_event_t *e) {
	(void)e;
	if (switcher_back_drag_active() || player_sheet_drag_active()) return;
	confirm_show("transfer_cancel_tidal", "transfer_cancel_note", "ok", cancel_confirmed, NULL);
}

static void report_line(const char *text) {
	size_t len = strlen(album_report);
	snprintf(album_report + len, sizeof(album_report) - len, "\n%s", text);
}

static void album_done(void *user) {
	tidal_album_result_t result = *(tidal_album_result_t *)user;
	free(user);
	snprintf(album_report, sizeof(album_report), tr("transfer_album_counts"), result.favourites, result.saved, result.queued);
	size_t summary_len = strlen(album_report);
	char line[192];
	if (result.linked) {
		snprintf(line, sizeof(line), tr("tidal_linked_tracks"), result.linked);
		report_line(line);
	}
	if (result.unavailable || result.excluded) {
		snprintf(line, sizeof(line), tr("transfer_unavailable"), result.unavailable, result.excluded);
		report_line(line);
	}
	if (result.empty) {
		snprintf(line, sizeof(line), tr("transfer_empty"), result.empty);
		report_line(line);
	}
	if (result.failed || result.failed_lists || result.missing_albums || result.missing_tracks ||
		result.local_error || result.queue_full || result.offline || result.signed_out) {
		report_line(tr("transfer_incomplete"));
		if (result.failed_lists & TIDAL_ALBUM_FAVOURITES) report_line(tr("favourite_albums"));
		if (result.failed_lists & TIDAL_ALBUM_SAVED) report_line(tr("tidal_saved_for_later"));
		if (result.failed) {
			snprintf(line, sizeof(line), "%s: %d", tr("albums"), result.failed);
			report_line(line);
		}
		if (result.failed || result.failed_lists) {
			if (result.last_status == 200) report_line(tr("tidal_unreadable_tidal_reply"));
			else if (!result.last_status) report_line(tr("tidal_no_reply"));
			else { snprintf(line, sizeof(line), "HTTP %d", result.last_status); report_line(line); }
		}
		if (result.missing_albums) {
			snprintf(line, sizeof(line), "%s: %d", tr("tidal_album_without_id"), result.missing_albums);
			report_line(line);
		}
		if (result.missing_tracks) {
			snprintf(line, sizeof(line), "%s: %d", tr("tidal_track_without_id"), result.missing_tracks);
			report_line(line);
		}
		if (result.local_error) report_line(tr(result.no_space ? "system_update_no_space" : "files_text_unreadable"));
		if (result.queue_full) report_line(tr("tidal_download_queue_full"));
		if (result.offline) report_line(tr("abs_queue_waiting_network"));
		if (result.signed_out) report_line(tr("tidal_sign_in_to_tidal"));
	}
	if (lv_screen_active() == downloadqueue_screen) { refresh(true); return; }
	char message[256];
	snprintf(message, sizeof(message), tr("tidal_album_download_queued_note"), result.queued);
	size_t len = strlen(message);
	snprintf(message + len, sizeof(message) - len, "%s", album_report + summary_len);
	if (lv_screen_active() == tidal_list_screen) gui_notify_popup(message);
	else toast_plain(message);
}

static void report_albums(tidal_album_result_t result) {
	tidal_album_result_t *copy = malloc(sizeof(*copy));
	if (!copy) return;
	*copy = result;
	if (!gui_post(album_done, copy)) free(copy);
}

static bool can_collect(void) {
	const char *reason = !tidalcache_ready() ? "download_no_card" : !network_ready() ? "enable_wi_fi_first" :
		!tidal_logged_in() ? "tidal_sign_in_to_tidal" : tidalkeep_state().collecting ? "transfer_adding" : NULL;
	if (reason) gui_notify_popup(reason);
	return !reason;
}

void downloadqueue_add_albums(unsigned sources) {
	if (!can_collect()) return;
#ifndef HOST_BUILD
	const char *card_root = storage_sd_root();
#endif
	if (!tidal_album_download_start(card_root, sources, report_albums)) {
		gui_notify_popup("download_failed");
		return;
	}
	album_report[0] = 0;
	if (lv_screen_active() == downloadqueue_screen) refresh(true);
	else toast_plain("transfer_adding");
}

static void both_confirmed(void *unused) {
	(void)unused;
	downloadqueue_add_albums(TIDAL_ALBUM_FAVOURITES | TIDAL_ALBUM_SAVED);
}

static void albums_clicked(lv_event_t *e) {
	(void)e;
	if (!can_collect()) return;
	char message[384];
	snprintf(message, sizeof(message), tr("transfer_albums_note"), tr(tidal_quality_labels[tidalkeep_quality()]));
	confirm_show("transfer_albums", message, "ok", both_confirmed, NULL);
}

static void paint_filters(void) {
	const char *names[] = {tr("podcast_filter_all"), "TIDAL", "ABS", tr("podcasts")};
	for (int i = 0; i < SOURCES; i++) {
		lv_obj_set_hidden(pills[i], i == FEEDS && !counts[i]);
		lv_label_set_text_fmt(lv_obj_get_child(pills[i], 0), "%s %d", names[i], counts[i]);
		settingsrow_pill_active(pills[i], i == filter);
	}
}

static void paint_controls(void) {
	bool show = !filter || filter == TIDAL;
	lv_obj_set_hidden(quality_row, !show);
	lv_obj_set_hidden(album_row, !show || tidal.collecting);
	lv_obj_set_hidden(controls, !show);
	lv_obj_set_hidden(cancel_btn, !tidal.collecting && !counts[TIDAL]);
	lv_label_set_text(lv_obj_get_child(pause_btn, 0), tr(tidal.paused ? "transfer_resume" : "transfer_pause"));
	settingsrow_pill_active(pause_btn, tidal.paused);
	settingsrow_pill_active(cancel_btn, false);
	if (show) {
		int q = tidalkeep_quality();
		const char *name = tr(tidal_quality_labels[q]);
		if (counts[TIDAL]) lv_label_set_text_fmt(quality_value, "%s × %d", name, tidalkeep_quality_count(q));
		else lv_label_set_text(quality_value, name);
	}
	const char *message = tidal.storage_paused ? tr("transfer_no_space") :
		tidal.collecting ? tr("transfer_adding") : album_report;
	lv_obj_set_hidden(notice, !show || !*message);
	lv_label_set_text(notice, message);
	lv_obj_set_hidden(storage, (filter && filter != SHELF) || (shelf_available && !shelf.storage_paused));
	lv_label_set_text(storage, tr(shelf_available ? "audiobookshelf_queue_storage_paused" : "audiobookshelf_queue_not_available"));
}

static void refresh(bool force) {
	unsigned previous = shelf.revision, feeds = feed_revision;
	bool storage_paused = shelf.storage_paused;
	bool available = abs_download_transfers(&shelf);
	tidalkeep_state_t next = tidalkeep_state();
	int tp = tidalcache_download_percent(next.current), fp;
	int native = podcastpage_downloads(&feed_revision, &fp);
	bool ready = network_ready();
	bool changed = force || next.revision != tidal.revision || available != shelf_available ||
		feeds != feed_revision || counts[SHELF] != shelf.count || ready != online || storage_paused != shelf.storage_paused;
	if (!changed && previous == shelf.revision && tp == tidal_percent && fp == feed_percent) return;
	online = ready;
	shelf_available = available;
	tidal = next;
	tidal_percent = tp;
	feed_percent = fp;
	active[TIDAL] = tidal.current != 0;
	active[SHELF] = shelf.active;
	active[FEEDS] = native > 0;
	counts[TIDAL] = tidal.pending + active[TIDAL] + tidal.failed;
	counts[SHELF] = shelf.count;
	counts[FEEDS] = native;
	counts[ALL] = counts[TIDAL] + counts[SHELF] + counts[FEEDS];
	if (filter == FEEDS && !native) filter = ALL;
	if (changed) {
		paint_filters();
		paint_controls();
		abs_list_note(list, counts[filter] ? NULL : tr("audiobookshelf_queue_none"));
		abs_list_set_count(list, counts[filter]);
	} else abs_list_refresh(list);
}

static void filter_clicked(lv_event_t *e) {
	if (switcher_back_drag_active() || player_sheet_drag_active()) return;
	filter = (source_t)(intptr_t)lv_event_get_user_data(e);
	abs_list_scroll_top(list);
	refresh(true);
}

static void tick(lv_timer_t *t) { (void)t; refresh(false); }

static void lifecycle(lv_event_t *e) {
	if (lv_event_get_code(e) == LV_EVENT_SCREEN_LOADED) {
		filter = ALL;
		refresh(true);
		lv_timer_resume(timer);
	} else {
		lv_timer_pause(timer);
		free(shelf.positions);
		shelf = (abs_transfer_view_t){0};
		if (lv_event_get_code(e) == LV_EVENT_DELETE) lv_timer_del(timer);
	}
}

static lv_obj_t *strip(lv_obj_t *parent) {
	lv_obj_t *row = lv_obj_create(parent);
	lv_obj_remove_style_all(row);
	lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_style_pad_gap(row, 8, 0);
	lv_obj_set_event_bubble(row, true);
	lv_obj_set_scrollable(row, false);
	return row;
}

static lv_obj_t *pill(lv_obj_t *parent, const char *key, int value, lv_event_cb_t action) {
	lv_obj_t *button = settingsrow_pill(parent, key, value, action);
	lv_obj_set_style_pad_hor(button, 14, 0);
	lv_obj_set_style_text_font(lv_obj_get_child(button, 0), &font_ui_20, 0);
	lv_obj_set_event_bubble(button, true);
	return button;
}

static lv_obj_t *note_label(lv_obj_t *parent) {
	lv_obj_t *label = lv_label_create(parent);
	lv_obj_set_width(label, lv_pct(100));
	lv_obj_add_style(label, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(label, &font_ui_18, 0);
	lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
	return label;
}

void downloadqueue_open(void) {
	if (lv_screen_active() != downloadqueue_screen) switch_screen(downloadqueue_screen);
}

void downloadqueue_init(gui_config_t *cfg) {
#ifdef HOST_BUILD
	card_root = cfg->sd_root_path;
#endif
	downloadqueue_screen = lv_obj_create(NULL);
	lv_obj_t *content = settingsrow_page(downloadqueue_screen, cfg, "transfer_queue");
	settingsrow_title_corner_slots(settingsrow_page_title(downloadqueue_screen), cfg, 0);
	lv_obj_t *tabs = strip(content);
	for (int i = 0; i < SOURCES; i++) pills[i] = pill(tabs, "podcast_filter_all", i, filter_clicked);
	quality_row = settingsrow_add(content, "transfer_quality", &quality_value, quality_clicked, NULL);
	lv_obj_set_height(quality_row, 68);
	lv_obj_set_style_text_font(quality_value, &font_ui_20, 0);
	controls = strip(content);
	pause_btn = pill(controls, "transfer_pause", 0, pause_clicked);
	cancel_btn = pill(controls, "transfer_cancel_tidal", 0, cancel_clicked);
	album_row = settingsrow_action(content, "transfer_albums", albums_clicked, NULL);
	lv_obj_set_height(album_row, 68);
	notice = note_label(content);
	storage = note_label(content);
	list = abs_list_create(&(abs_list_config_t){.parent = content, .row_height = 112, .row_gap = 8,
		.bind = bind_transfer, .click = clicked, .download_percent = percent});
	timer = lv_timer_create(tick, 500, NULL);
	lv_timer_pause(timer);
	lv_obj_add_event_cb(downloadqueue_screen, lifecycle, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(downloadqueue_screen, lifecycle, LV_EVENT_SCREEN_UNLOADED, NULL);
	lv_obj_add_event_cb(downloadqueue_screen, lifecycle, LV_EVENT_DELETE, NULL);
	switcher_attach_back_gesture(downloadqueue_screen);
	player_sheet_attach_drag(downloadqueue_screen, true);
	player_sheet_attach_drag(content, true);
}
