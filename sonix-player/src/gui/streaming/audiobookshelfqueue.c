#include "audiobookshelfqueue.h"
#include "src/gui/shell/confirm.h"
#include "src/system/core/storage_size.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "abslist.h"
#include "src/gui/fonts/fonts.h"
#include "src/gui/library/filespage.h"
#include "src/gui/shell/download_progress.h"
#include "src/gui/shell/popover.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "src/gui/nowplaying/player.h"
#include "src/system/core/lang.h"
#include "src/system/streaming/abs_download.h"

// ---------------------------------------------------------------------------
// The queue screen (spec §8.1, §8.5 line 579).
//
// One screen, built once: a clear-finished action row, a storage-paused note
// and the pooled download rows. State flows one way, on one cadence: the
// screen's lv_timer copies the engine's coalesced snapshot into one
// screen-lifetime buffer (allocated when the screen loads, freed when it
// unloads) and repaints only when the snapshot's generation, job set, per-job
// progress bytes or the storage pause actually changed — so a 32 KiB file
// read costs nothing in the GUI and a long transfer repaints at the poll rate,
// never faster (§8.1: "polls a coalesced snapshot at 4 Hz or slower; the
// worker does not post an LVGL event for every read").
//
// Rows are the shared abslist pool: twelve row widgets bound to the snapshot
// by data index, so a queue of any length (≤16 jobs, §8.1) costs the same
// twelve-row tree, and scrolling rebinds instead of allocating.
//
// Commands run straight on the GUI thread through abs_download_*() — each is
// a transactional, mutex-brief engine call returning an English error, which
// lands in a toast. There is no HTTP, no SQLite and no worker logic in this
// file; the screen only mirrors and commands the queue (§8.5 line 579).
// ---------------------------------------------------------------------------

// §8.1: "4 Hz or slower". One constant, asserted structurally by the queue
// smoke (tools/audiobookshelf-queueui-smoke.sh) so the cadence cannot drift.
#define ABS_QUEUE_POLL_MS 250

typedef enum {
	QUEUE_ACT_PAUSE = 0,
	QUEUE_ACT_RESUME,
	QUEUE_ACT_CANCEL,
	QUEUE_ACT_REMOVE,
	QUEUE_ACT_RETRY,
	QUEUE_ACT_NEXT,
	QUEUE_ACT_COUNT
} queue_action_t;

static const char *const action_keys[QUEUE_ACT_COUNT] = {
	[QUEUE_ACT_PAUSE] = "audiobookshelf_queue_pause",
	[QUEUE_ACT_RESUME] = "audiobookshelf_queue_resume",
	[QUEUE_ACT_CANCEL] = "audiobookshelf_queue_cancel",
	[QUEUE_ACT_REMOVE] = "audiobookshelf_queue_remove",
	[QUEUE_ACT_RETRY] = "audiobookshelf_queue_retry",
	[QUEUE_ACT_NEXT] = "queue_add_next",
};

static const char *const state_keys[ABS_DL_STATE_COUNT] = {
	[ABS_DL_QUEUED] = "abs_queue_queued",
	[ABS_DL_FETCHING] = "abs_queue_fetching",
	[ABS_DL_DOWNLOADING] = "abs_queue_downloading",
	[ABS_DL_PAUSING] = "abs_queue_stopping",
	[ABS_DL_PAUSED] = "abs_queue_paused",
	[ABS_DL_WAITING_NETWORK] = "abs_queue_waiting_network",
	[ABS_DL_FINALIZING] = "abs_queue_finalizing",
	[ABS_DL_DONE] = "abs_queue_done",
	[ABS_DL_FAILED] = "abs_queue_failed",
	[ABS_DL_CANCELLED] = "abs_queue_cancelled",
};

#define QUEUE_ROW_ACTIONS_MAX 3

// Popover action closures. One popover exists at a time, so a small static
// pool carries the job id + action from the menu build to the invocation —
// popover_show() copies the items but must keep pointing at live cells.
typedef struct {
	long long job_id;
	unsigned card;
	int action;
} queue_action_cell_t;
#define QUEUE_ACTION_CELLS QUEUE_ROW_ACTIONS_MAX

static lv_obj_t *queue_screen, *book_files_row;
static bool podcasts_only;
static lv_obj_t *content;
static abs_list_t *list;
static lv_obj_t *clear_row;
static lv_obj_t *storage_note;
static lv_timer_t *poll_timer;

// The poll keeps a reusable snapshot only while the screen is loaded.
static abs_download_snapshot_t *snap;
static bool unavailable_shown;

static queue_action_cell_t action_cells[QUEUE_ACTION_CELLS];

// Telemetry the queue smoke reads from the log to prove the poll coalesces
// (4 Hz ticks, repaints only on change).
static unsigned poll_count;
static unsigned repaint_count;

static void poll_once(void);
static void queue_screen_loaded_cb(lv_event_t *e);
static void queue_screen_unloaded_cb(lv_event_t *e);
static void queue_screen_delete_cb(lv_event_t *e);
static void clear_finished_cb(lv_event_t *e);
static void queue_action_cb(void *user);

lv_obj_t *audiobookshelfqueue_screen(void) {
	return queue_screen;
}

static void open_queue(bool podcasts) {
	if (!queue_screen) return;
	podcasts_only = podcasts;
	lv_obj_set_hidden(book_files_row, podcasts);
	lv_label_set_text(settingsrow_page_title(queue_screen), tr(podcasts ? "abs_podcast_transfer_queue" : "abs_book_downloads"));
	switch_screen(queue_screen);
}

void audiobookshelfqueue_open(void) { open_queue(false); }
void audiobookshelfqueue_open_podcasts(void) { open_queue(true); }

// The §8.1 allowed-actions table, as the row menu offers it. PAUSING and
// FINALIZING rows open nothing: both are worker-owned transitional states
// ("Stop requested" waits for the ack; the atomic finalize cannot be safely
// torn) and per the table offer no action.
static void queue_row_click(void *user, int index, lv_obj_t *row) {
	(void)user;
	if (!snap || !row || index < 0 || index >= snap->job_count) return;
	const abs_download_job_t *job = &snap->jobs[index];
	audiobookshelfqueue_actions(row, job->id, job->state, abs_download_card_generation());
}

void audiobookshelfqueue_actions(lv_obj_t *row, long long id, abs_download_state_t state, unsigned card) {
	int actions[QUEUE_ROW_ACTIONS_MAX];
	int offers = 0;
	switch (state) {
	case ABS_DL_QUEUED:
		actions[offers++] = QUEUE_ACT_NEXT;
		/* fall through */
	case ABS_DL_FETCHING:
	case ABS_DL_DOWNLOADING:
	case ABS_DL_WAITING_NETWORK:
		actions[offers++] = QUEUE_ACT_PAUSE;
		actions[offers++] = QUEUE_ACT_CANCEL;
		break;
	case ABS_DL_PAUSED:
		actions[offers++] = QUEUE_ACT_RESUME;
		actions[offers++] = QUEUE_ACT_REMOVE;
		actions[offers++] = QUEUE_ACT_CANCEL;
		break;
	case ABS_DL_DONE:
		actions[offers++] = QUEUE_ACT_REMOVE;
		break;
	case ABS_DL_FAILED:
	case ABS_DL_CANCELLED:
		actions[offers++] = QUEUE_ACT_RETRY;
		actions[offers++] = QUEUE_ACT_REMOVE;
		break;
	default:
		return;
	}

	popover_item_t items[QUEUE_ROW_ACTIONS_MAX];
	for (int i = 0; i < offers; i++) {
		action_cells[i] = (queue_action_cell_t){.job_id = id, .card = card, .action = actions[i]};
		items[i] = (popover_item_t){.label = tr(action_keys[actions[i]]),
									.action = queue_action_cb,
									.user = &action_cells[i],
									.checked = false};
	}
	popover_show(row, items, offers);
}

static void queue_action_cb(void *user) {
	queue_action_cell_t *cell = user;
	if (!cell || cell->card != abs_download_card_generation()) return;
	char error[ABS_DL_ERROR_MAX];
	bool ok;
	switch (cell->action) {
	case QUEUE_ACT_PAUSE:
		ok = abs_download_pause(cell->job_id, error, sizeof(error));
		break;
	case QUEUE_ACT_RESUME:
		ok = abs_download_resume(cell->job_id, error, sizeof(error));
		break;
	case QUEUE_ACT_CANCEL:
		ok = abs_download_cancel(cell->job_id, error, sizeof(error));
		break;
	case QUEUE_ACT_REMOVE:
		ok = abs_download_remove(cell->job_id, error, sizeof(error));
		break;
	case QUEUE_ACT_RETRY:
		ok = abs_download_retry(cell->job_id, error, sizeof(error));
		break;
	case QUEUE_ACT_NEXT:
		ok = abs_download_next(cell->job_id, error, sizeof(error));
		break;
	default:
		return;
	}
	// Failures are engine-shaped English errors (a busy job refuses, a card
	// swap disarms, FINALIZING defers); the row keeps its state either way and
	// the next poll repaints whatever the queue actually decided.
	if (!ok) toast_error(error[0] ? error : tr("audiobookshelf_request_failed"));
}

static void clear_podcast_queue(void *user) {
	(void)user;
	if (podcasts_only && lv_screen_active() == queue_screen && !abs_download_clear_podcast_queue())
		toast_error(tr("audiobookshelf_request_failed"));
	poll_once();
}

static void clear_finished_cb(lv_event_t *e) {
	(void)e;
	if (podcasts_only) {
		confirm_show("abs_podcast_clear_queue", "abs_podcast_clear_queue_note", "ok", clear_podcast_queue, NULL);
		return;
	}
	char error[ABS_DL_ERROR_MAX];
	if (!abs_download_clear_finished_kind(ABS_DL_KIND_BOOK, error, sizeof(error)))
		toast_error(error[0] ? error : tr("audiobookshelf_request_failed"));
}

static int queue_download_percent(void *user, int index) {
	(void)user;
	if (!snap || index < 0 || index >= snap->job_count) return DOWNLOAD_PROGRESS_HIDDEN;
	return audiobookshelfqueue_percent(&snap->jobs[index]);
}

const char *audiobookshelfqueue_state(abs_download_state_t state) { return tr(state_keys[state]); }

int audiobookshelfqueue_percent(const abs_download_job_t *job) {
	if (job->state == ABS_DL_FINALIZING) return 99;
	if (job->state == ABS_DL_FETCHING) return DOWNLOAD_PROGRESS_UNKNOWN;
	if (job->state != ABS_DL_DOWNLOADING) return DOWNLOAD_PROGRESS_HIDDEN;
	if (job->file_count <= 0 || job->bytes_total <= 0) return DOWNLOAD_PROGRESS_UNKNOWN;
	double file = (double)job->bytes_done / job->bytes_total;
	if (file < 0) file = 0;
	if (file > 1) file = 1;
	int percent = (int)(100.0 * (job->file_index + file) / job->file_count);
	return percent < 0 ? 0 : percent > 99 ? 99 : percent;
}

// Row text for one pooled row: title over "<state> · <progress>". Progress is
// the worker's own coarse counters (file index / byte counters, §8.2), so the
// whole-book percentage is the same weighted shape the old modal showed —
// moved down from the modal's per-read callback to this 4 Hz poll.
static void queue_row_bind(void *user, int index, char *title, size_t title_size,
						   char *subtitle, size_t subtitle_size) {
	(void)user;
	if (title_size) title[0] = '\0';
	if (subtitle_size) subtitle[0] = '\0';
	if (!snap || index < 0 || index >= snap->job_count) return;
	const abs_download_job_t *job = &snap->jobs[index];

	snprintf(title, title_size, "%s",
			 job->title[0] ? job->title : tr("audiobookshelf_queue_untitled"));
	const char *state = audiobookshelfqueue_state(job->state);

	if (job->state == ABS_DL_DONE && job->committed_bytes > 0) {
		char size[24];
		storage_size_format((uint64_t)job->committed_bytes, size, sizeof(size));
		snprintf(subtitle, subtitle_size, "%s · %s", state, size);
	} else if (job->state == ABS_DL_DOWNLOADING) {
		int percent = queue_download_percent(user, index);
		char file_of[64];
		if (job->file_count > 0) {
			snprintf(file_of, sizeof(file_of), tr("audiobookshelf_queue_file_of"),
					 job->file_index + 1, job->file_count);
		} else {
			file_of[0] = '\0';
		}
		if (percent >= 0 && file_of[0])
			snprintf(subtitle, subtitle_size, "%s · %d%% · %s", state, percent, file_of);
		else if (percent >= 0)
			snprintf(subtitle, subtitle_size, "%s · %d%%", state, percent);
		else if (file_of[0])
			snprintf(subtitle, subtitle_size, "%s · %s", state, file_of);
		else
			snprintf(subtitle, subtitle_size, "%s", state);
	} else if (job->state == ABS_DL_FAILED && job->error[0]) {
		// §8.4: the stored message is already sanitized English; the row never
		// invents stage-specific wording on top of it.
		snprintf(subtitle, subtitle_size, "%s — %s", state, job->error);
	} else {
		snprintf(subtitle, subtitle_size, "%s", state);
	}
}

static bool queue_has_terminal(void) {
	if (!snap) return false;
	for (int i = 0; i < snap->job_count; i++) {
		if (snap->jobs[i].state == ABS_DL_DONE || snap->jobs[i].state == ABS_DL_FAILED ||
			snap->jobs[i].state == ABS_DL_CANCELLED)
			return true;
	}
	return false;
}

// One poll tick: copy the snapshot (§8.1) and repaint only on change. A
// refused snapshot (quiesced card / DB swap) parks the rows on the
// not-available note until a lifecycle re-init re-arms the queue.
static void poll_once(void) {
	poll_count++;
	if (!snap) return;
	bool changed;
	if (!abs_download_snapshot_update(snap, &changed)) {
		if (unavailable_shown) return;
		unavailable_shown = true;
		repaint_count++;
		abs_list_set_count(list, 0);
		abs_list_note(list, tr("audiobookshelf_queue_not_available"));
		lv_obj_set_hidden(clear_row, true);
		lv_obj_set_hidden(storage_note, true);
		return;
	}

	unavailable_shown = false;
	if (!changed) return;
	int visible = 0;
	for (int i = 0; i < snap->job_count; i++) {
		if (strcmp(snap->jobs[i].kind, podcasts_only ? ABS_DL_KIND_EPISODE : ABS_DL_KIND_BOOK) ||
			(podcasts_only && snap->jobs[i].state == ABS_DL_DONE)) continue;
		if (visible != i) snap->jobs[visible] = snap->jobs[i];
		visible++;
	}
	snap->job_count = visible;
	repaint_count++;

	lv_obj_set_hidden(storage_note, !snap->storage_paused);
	lv_label_set_text(settingsrow_name_label(clear_row), tr(podcasts_only ? "abs_podcast_clear_queue" : "audiobookshelf_queue_clear_finished"));
	lv_obj_set_hidden(clear_row, podcasts_only ? visible == 0 : !queue_has_terminal());

	// Note first, count second: the pooled renderer skips a rebind while the
	// note is up, so the ordering decides which view the rebind lands on.
	abs_list_note(list, snap->job_count == 0 ? tr("audiobookshelf_queue_none") : NULL);
	abs_list_set_count(list, snap->job_count);
}

static void poll_timer_cb(lv_timer_t *timer) {
	(void)timer;
	poll_once();
}

// The queue lives while the screen does: the snapshot buffer allocates on
// load, the poll timer only ticks on it, and a close parks both — an open
// queue screen costs its buffer, a closed one nothing.
static void queue_screen_loaded_cb(lv_event_t *e) {
	(void)e;
	if (!snap) snap = calloc(1, sizeof(*snap));
	unavailable_shown = false;
	if (poll_timer) lv_timer_resume(poll_timer);
	poll_once(); // paint the present state before the first tick
}

static void queue_screen_unloaded_cb(lv_event_t *e) {
	(void)e;
	if (poll_timer) lv_timer_pause(poll_timer);
	// One bounded line for the §8.1 coalescing shape: 4 Hz ticks, repaints
	// only on change (the queue smoke reads it to assert both).
	printf("audiobookshelf: queue screen closed after %u poll ticks (%u repaints)\n",
		   poll_count, repaint_count);
	if (snap) {
		abs_download_snapshot_release(snap);
		free(snap);
		snap = NULL;
	}
}

// Process teardown deletes screens without unloading them first: the buffer
// and the poll timer must both go with it.
static void queue_screen_delete_cb(lv_event_t *e) {
	(void)e;
	if (poll_timer) {
		lv_timer_del(poll_timer);
		poll_timer = NULL;
	}
	if (snap) {
		abs_download_snapshot_release(snap);
		free(snap);
		snap = NULL;
	}
}

static void open_book_files_cb(lv_event_t *e) {
	(void)e;
	if (!filespage_open_subfolder("Audiobooks/Audiobookshelf")) toast_error("audiobookshelf_queue_none");
}

void audiobookshelfqueue_init(gui_config_t *cfg) {
	queue_screen = lv_obj_create(NULL);
	content = settingsrow_page(queue_screen, cfg, "abs_book_downloads");

	// The clear-finished action and the storage note above the rows, toggled
	// by the poll when the queue has something to say. Both just hide — the
	// row pool is untouched either way.
	clear_row = settingsrow_action(content, "audiobookshelf_queue_clear_finished",
								   clear_finished_cb, NULL);
	storage_note = lv_label_create(content);
	lv_label_set_long_mode(storage_note, LV_LABEL_LONG_WRAP);
	lv_label_set_text(storage_note, tr("audiobookshelf_queue_storage_paused"));
	lv_obj_set_width(storage_note, lv_pct(100));
	lv_obj_set_style_text_align(storage_note, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(storage_note, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(storage_note, &font_ui_20, 0);
	lv_obj_set_style_pad_ver(storage_note, 12, 0);
	lv_obj_set_hidden(storage_note, true);

	abs_list_config_t cfg_list = {
		.parent = content,
		.row_height = 112, // two-line shape, the book-list card: title over progress
		.row_gap = 8,
		.bind = queue_row_bind,
		.click = queue_row_click,
		.download_percent = queue_download_percent,
		.user = NULL,
	};
	list = abs_list_create(&cfg_list);
	abs_list_note(list, tr("audiobookshelf_queue_none"));
	book_files_row = settingsrow_add(content, "abs_manage_book_files", NULL, open_book_files_cb, NULL);

	poll_timer = lv_timer_create(poll_timer_cb, ABS_QUEUE_POLL_MS, NULL);
	lv_timer_pause(poll_timer); // ticks only while the screen is loaded

	lv_obj_add_event_cb(queue_screen, queue_screen_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	lv_obj_add_event_cb(queue_screen, queue_screen_unloaded_cb, LV_EVENT_SCREEN_UNLOADED, NULL);
	lv_obj_add_event_cb(queue_screen, queue_screen_delete_cb, LV_EVENT_DELETE, NULL);
	// Rows sit on the scrolling content, the swipe home gesture rides the
	// screen: both attached, like every streaming page.
	switcher_attach_back_gesture(queue_screen);
	player_sheet_attach_drag(queue_screen, true);
	player_sheet_attach_drag(content, true);
	(void)cfg;
}
