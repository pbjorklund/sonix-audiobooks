#include "audiobookshelfpage.h"
#include "audiobookshelfdetail.h"
#include "audiobookshelfprofiles.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "abslist.h"
#include "abs_nav_cache.h"
#include "src/system/net/network_ready.h"
#include "audiobookshelfqueue.h"
#include "src/gui/fonts/fonts.h"
#include "src/gui/library/audiobooks.h"
#include "src/gui/nowplaying/player.h"
#include "src/system/device/power.h"
#include "src/gui/nowplaying/cover.h"
#include "src/gui/nowplaying/coverloader.h"
#include "src/gui/shell/icons.h"
#include "src/gui/shell/confirm.h"
#include "src/gui/shell/download_progress.h"
#include "src/gui/shell/keyboard.h"
#include "src/gui/shell/popover.h"
#include "src/gui/shell/settingsrow.h"
#include "src/gui/shell/switcher.h"
#include "src/gui/shell/theme.h"
#include "src/gui/shell/toast.h"
#include "src/system/core/config.h"
#include "src/system/core/lang.h"
#include "src/system/core/utils.h"
#include "src/system/device/system.h"
#include "src/system/library/audiobookdb.h"
#include "src/system/net/wifi.h"
#include "src/system/playback/audiobook.h"
#include "src/system/playback/device_state.h"
#include "src/system/streaming/abs_episode_bulk.h"
#include "src/system/streaming/abs_episode_cleanup.h"
#include "src/system/streaming/abs_episode_stream.h"
#include "src/system/streaming/abs_local_match.h"
#include "src/system/streaming/abs_show_reader.h"
#include "src/system/library/description.h"
#include "src/system/streaming/abs_cover.h"
#include "src/system/streaming/abs_download.h"
#include "src/system/streaming/abs_profiles.h"
#include "src/system/streaming/audiobookshelf.h"

#include <ctype.h>

#define ABS_LIBRARY_MAX 16

lv_obj_t *audiobookshelf_screen;

static gui_config_t *config;
static lv_obj_t *content;
static lv_obj_t *page_title, *pod_bulk_button;
static lv_obj_t *search_screen, *search_field;
static keyboard_t *search_keyboard;
static char search_query[ABS_NAME_MAX];
static bool returning_from_search;

// The view chain: libraries -> books (browse or search) -> filter kinds ->
// one group's values. Back walks the same chain in reverse: a filtered book
// list returns to its group list, a group list to the filter kinds, the
// filter kinds to the books they came from, and books to the libraries.
typedef enum { VIEW_LIBRARIES = 0, VIEW_ITEMS, VIEW_FILTERS, VIEW_GROUPS, VIEW_HOME,
	VIEW_POD_HOME, VIEW_POD_SHOWS, VIEW_POD_LATEST, VIEW_POD_EPISODES, VIEW_POD_DOWNLOADS, VIEW_POD_LOCAL_SHOW, VIEW_POD_DETAIL } view_t;
static view_t view;
static char library_id[ABS_ID_MAX];
static char library_name[ABS_NAME_MAX];
static char selected_id[ABS_ID_MAX];
static char selected_title[ABS_NAME_MAX];
static char selected_local_book[1280];
// The §8.1 line-693 identity seed: what the download dedupes/queues with and
// what the row's first remote-progress hint is. Values only — a full book
// model is never retained for a queued download.
static double selected_progress;
static bool selected_finished;
static double selected_duration;
static char filter_title[ABS_NAME_MAX]; // display name of the active filter value

static abs_browse_query_t browse_query;
typedef struct {
	audiobookshelf_item_t items[2][ABS_HOME_PER_SHELF];
	char covers[2][ABS_HOME_PER_SHELF][ABS_COVER_PATH_MAX];
	int counts[2];
} home_t;
static home_t *home;
static bool detail_from_home;
static audiobookshelf_item_t *page_items;
static int page_count, page_total;
static bool search_overflow; // a usable 101st match exists (§10.1)

static audiobookshelf_library_t libraries[ABS_LIBRARY_MAX];
static int library_count;
static audiobookshelf_library_t *groups; // one §10.2 projection, swapped under job_lock
static int group_count, group_page;
static abs_browse_filter_t group_kind;
static bool group_truncated;
static int group_oversized;

static abs_list_t *books_list; // the pooled rows currently on screen (null once cleaned)

static void draw_libraries(void);
static void draw_books(void);
static void draw_home(void);
static void draw_filters(void);
static void draw_groups(void);
static void book_row_bind(void *user, int index, char *title, size_t title_size,
						  char *subtitle, size_t subtitle_size);
static void group_row_bind(void *user, int index, char *title, size_t title_size,
						   char *subtitle, size_t subtitle_size);
static void item_click_cb(void *user, int index, lv_obj_t *row);
static void group_click_cb(void *user, int index, lv_obj_t *row);
static void group_page_cb(lv_event_t *e);
static void open_search_cb(lv_event_t *e);
static void search_accept_cb(lv_event_t *e);
static void sort_menu_cb(lv_event_t *e);
static void filter_menu_cb(lv_event_t *e);
static void all_books_cb(lv_event_t *e);
static void open_filter_kind_cb(lv_event_t *e);
static void request_group_kind(abs_browse_filter_t kind);
static void library_clicked_cb(lv_event_t *e);
static void draw_podcasts(void);
static void clear_podcasts(void);
static void pod_downloads_cb(lv_event_t *e);

typedef enum { JOB_NONE = 0, JOB_TEST, JOB_LIBRARIES, JOB_BROWSE, JOB_SEARCH, JOB_GROUPS, JOB_LINK, JOB_DETAIL, JOB_HOME,
	JOB_POD_SHOWS, JOB_POD_LATEST, JOB_POD_EPISODES, JOB_POD_DOWNLOADS, JOB_POD_LOCAL_SHOW, JOB_POD_DETAIL, JOB_POD_ENQUEUE, JOB_POD_REMOVE, JOB_POD_PLAY, JOB_POD_REMOVE_PLAN, JOB_POD_BULK_DOWNLOAD } job_kind_t;
typedef struct {
	job_kind_t kind;
	uint32_t generation; // browse generation at submit time (§11.4)
	abs_browse_query_t query; // JOB_BROWSE: the complete, immutable query (§10.2)
	char id[ABS_ID_MAX];
	char text[ABS_NAME_MAX];   // JOB_SEARCH text
	abs_browse_filter_t group; // JOB_GROUPS kind
	char path[1280];
	// §9.2: JOB_DETAIL carries the tapped item's identity as a copy -- the
	// active profile id (empty in the §11.1 migration window), the library
	// the tap came from, and the row's display title. The worker never
	// reads the page's statics and never holds a browse-page index; the
	// display seed the detail screen paints while loading lives in the
	// detail module (open() copies it there).
	char profile_id[ABS_PROFILE_ID_MAX];
	char library_id[ABS_ID_MAX];
	char title[ABS_NAME_MAX];
	char episode_id[ABS_ID_MAX];
	int page;
	bool finished_only, background;
	bool pod_local_only;
	bool pod_keep_playing;
	char next_episode_id[ABS_ID_MAX], next_title[ABS_NAME_MAX];
	int podcast_filter, podcast_order;
	unsigned podcast_download_states;
} job_t;

static job_t pod_retry;
static bool pod_error, pod_more;
static bool pod_episode_desc = true;
static abs_episode_sort_t pod_episode_sort;
static bool pod_show_by_date, pod_show_desc;
static unsigned pod_show_states = ABS_EP_ALL, pod_download_states = ABS_EP_ALL;
static int pod_latest_filter = 1; // 1 unheard, 2 heard
static int pod_rows[ABS_PAGE_LIMIT];
static int pod_visible;
static char pod_error_text[ABS_DL_ERROR_MAX];
static audiobookshelf_item_t *pod_shows;
static abs_episode_row_t *pod_episodes;
static abs_episode_t *pod_detail;
static int pod_show_count, pod_episode_count, pod_page, pod_show_page;
static int pod_show_scroll, pod_episode_scroll;
static char pod_show_id[ABS_ID_MAX], pod_show_name[ABS_NAME_MAX], pod_search[ABS_NAME_MAX];
static char pod_detail_title[ABS_NAME_MAX];
static view_t pod_detail_from;
static http_op_t pod_show_op;
static char pod_local_path[SONIX_LINKED_PATH_MAX];
static abs_download_state_t pod_download_state = ABS_DL_STATE_COUNT;
static lv_obj_t *pod_download_status_label, *pod_download_ring;
static unsigned pod_list_download_revision;
static bool pod_list_wifi;
static char pod_cover_path[ABS_COVER_PATH_MAX];
static abs_episode_manifest_t pod_identity;
static char pod_list_server[ABS_SERVER_MAX], pod_list_owner[ABS_ID_MAX];
static abs_list_t *pod_list;
static abs_episode_removal_t pod_removal;
static int pod_downloads_page;
static char pod_remove_show[ABS_ID_MAX], pod_remove_title[ABS_NAME_MAX];
_Static_assert(ABS_LIST_ROW_POOL == COVERLOADER_ABS_EPISODE_COUNT, "Podcast cover slots must match the row pool");
static struct {
	lv_obj_t *widget;
	char show[ABS_ID_MAX];
	cover_image_t pixels;
	bool requested, pending;
} pod_art[ABS_LIST_ROW_POOL];
static bool pod_played;
static void run_loading(const job_t *job);

// The newest request owns the visible generation.
static pthread_mutex_t job_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t job_cond = PTHREAD_COND_INITIALIZER;
static job_t pending;
static bool have_pending;
static bool worker_started;
static bool busy; // a request is in flight or queued (GUI-thread view)
static uint32_t browse_generation = 0;

typedef struct {
	job_kind_t kind;
	bool ok, background;
	uint32_t generation;
	char error[256];
	// §9.2 JOB_DETAIL handoff: the worker-owned detail model travels once,
	// worker → GUI-thread consume, and dies on both discard paths (stale
	// here, screen-left in the detail module). Other jobs never set it.
	audiobookshelf_detail_t *payload;
	home_t *home;
	audiobookshelf_library_t *found_libraries;
	int found_count;
	audiobookshelf_item_t *pod_shows;
	abs_episode_row_t *pod_episodes;
	abs_episode_t *pod_detail;
	int pod_count;
	bool pod_more;
	int pod_page;
	abs_episode_removal_t removal;
	char pod_list_server[ABS_SERVER_MAX], pod_list_owner[ABS_ID_MAX];
	char pod_local_path[SONIX_LINKED_PATH_MAX];
	abs_episode_manifest_t pod_identity;
	bool pod_played;
	abs_detail_local_t local;
	char local_path[1280];
	// §9.1 wave 2: the cached authenticated cover file for the accepted
	// model, empty when the cover could not be fetched (§9.2: the detail
	// stays text-only; the metadata job is not failed by it). A path only --
	// the hashed cache name carries no credential by construction (§9.3).
	char cover_path[1280];
} job_result_t;

static size_t pod_cache_row_size(job_kind_t kind) {
	return kind == JOB_POD_SHOWS ? sizeof(audiobookshelf_item_t) :
		kind == JOB_POD_LATEST || kind == JOB_POD_EPISODES ? sizeof(abs_episode_row_t) : 0;
}

static abs_nav_key_t pod_key(const job_t *job) {
	abs_nav_key_t key = {.kind = job->kind, .page = job->page, .card = abs_download_card_generation(),
		.order = job->kind == JOB_POD_SHOWS ? job->podcast_order : 0,
		.filter = job->kind == JOB_POD_LATEST ? job->podcast_filter : 0};
	strcpy(key.profile, job->profile_id);
	strcpy(key.library, job->library_id);
	strcpy(key.item, job->id);
	strcpy(key.search, job->text);
	return key;
}

static lv_timer_t *queue_watch_timer;
static bool queue_watch_busy;
static int downloads_badge;
static bool downloads_badge_dirty;

static bool wifi_connected(void) { return network_ready(); }

static void show_note(const char *message) {
	lv_obj_t *note = lv_label_create(content);
	lv_label_set_text(note, tr(message));
	lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(note, lv_pct(100));
	lv_obj_set_style_text_align(note, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(note, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(note, &font_ui_22, 0);
	lv_obj_set_style_pad_ver(note, 22, 0);
}

// The same, for text that is data (a search string, a formatted count) rather
// than a translation key.
static void show_note_text(const char *text) {
	lv_obj_t *note = lv_label_create(content);
	lv_label_set_text(note, text);
	lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
	lv_obj_set_width(note, lv_pct(100));
	lv_obj_set_style_text_align(note, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_add_style(note, &theme_style_text_dim, 0);
	lv_obj_set_style_text_font(note, &font_ui_22, 0);
	lv_obj_set_style_pad_ver(note, 22, 0);
}

static void clear_browse_state(void) {
	pthread_mutex_lock(&job_lock);
	browse_generation++; // invalidate every in-flight or queued old-profile result
	busy = have_pending = false;
	view = VIEW_LIBRARIES;
	free(home);
	home = NULL;
	detail_from_home = false;
	library_count = 0;
	abs_nav_cache_clear();
	free(page_items);
	page_items = NULL;
	page_count = page_total = 0;
	search_overflow = false;
	free(groups);
	groups = NULL;
	group_count = group_page = 0;
	group_kind = ABS_FILTER_NONE;
	group_truncated = false;
	group_oversized = 0;
	memset(&browse_query, 0, sizeof(browse_query));
	library_id[0] = library_name[0] = search_query[0] = '\0';
	filter_title[0] = '\0';
	selected_id[0] = selected_title[0] = '\0';
	selected_local_book[0] = '\0';
	// §9.2: the open detail belongs to the browsing session that opened it --
	// its identity and any accepted model go with it.
	audiobookshelfdetail_forget();
	clear_podcasts();
	pthread_mutex_unlock(&job_lock);
}

// Profile changes invalidate all account-scoped pages.
static void profile_selected_cb(void *user) {
	(void)user;
	clear_browse_state();
	draw_libraries();
	if (!audiobookshelf_configured() || !wifi_connected()) return;
	job_t job = {.kind = JOB_LIBRARIES};
	run_loading(&job);
}

// A credential edit invalidates cached rows before validation.
static void validate_profile_cb(void *user) {
	(void)user;
	clear_browse_state();
	if (!wifi_connected()) { gui_notify_popup("enable_wi_fi_first"); return; }
	job_t job = {.kind = JOB_TEST};
	run_loading(&job);
}

// The active profile was removed (other profiles may remain): clear remote
// state and show the unconfigured view, as a fresh store would. Selecting one
// of the remaining profiles is a deliberate tap from the picker.
static void active_lost_cb(void *user) {
	(void)user;
	clear_browse_state();
	draw_libraries();
}

static void open_profiles_cb(lv_event_t *e) {
	(void)e;
	// No busy guard, as with setup: switching profile during an in-flight
	// download is safe by design (§11.4 -- a switch does not touch queue jobs,
	// and every request resolves its own credentials).
	switch_screen(audiobookshelfprofiles_screen());
}


// Display the profile name, or its normalized server if it has no name.
static void top_row_label(char *out, size_t size) {
	char active_id[ABS_PROFILE_ID_MAX];
	if (!abs_profiles_active(active_id, sizeof(active_id))) {
		// No active profile: the legacy (0.5.0 / migration-window) display.
		const char *server = audiobookshelf_server();
		snprintf(out, size, "%s", server[0] ? server : tr("audiobookshelf_not_configured"));
		return;
	}
	abs_profile_t profiles[ABS_PROFILE_MAX];
	int count = abs_profiles_list(profiles, ABS_PROFILE_MAX);
	for (int i = 0; i < count; i++) {
		if (strcmp(profiles[i].id, active_id) != 0) continue;
		memset(profiles[i].token, 0, sizeof(profiles[i].token));
		snprintf(out, size, "%s", profiles[i].name[0] ? profiles[i].name : profiles[i].server);
		return;
	}
	snprintf(out, size, "%s", audiobookshelf_server());
}

// Superseded jobs cannot publish into a newer navigation generation.
static void submit(const job_t *job) {
	job_t queued = *job;
	bool releases_page = job->kind == JOB_BROWSE || job->kind == JOB_SEARCH ||
						 job->kind == JOB_GROUPS;
	pthread_mutex_lock(&job_lock);
	queued.generation = ++browse_generation;
	http_op_cancel(&pod_show_op); // A new browse takes priority over background cleanup.
	if (releases_page) {
		free(page_items);
		page_items = NULL;
		page_count = page_total = 0;
		search_overflow = false;
	}
	pending = queued;
	have_pending = true;
	busy = !job->background;
	pthread_cond_signal(&job_cond);
	pthread_mutex_unlock(&job_lock);
}

static void run_loading(const job_t *job) {
	pthread_mutex_lock(&job_lock);
	bool first = !busy; // the busy toast stays up while anything is queued
	pthread_mutex_unlock(&job_lock);
	if (first) toast_busy("loading");
	submit(job);
}

// A queue crossing schedules any pending resume import.
static void queue_watch_observe(void) {
	downloads_badge_dirty = false;
	abs_download_snapshot_t snap = {0};
	if (!abs_download_snapshot(&snap)) {
		// Queue disarmed (card absent / quiesced): the badge has nothing to
		// count. A re-init makes the next observation see the rows again.
		abs_download_snapshot_release(&snap);
		downloads_badge = 0;
		return;
	}
	int pending = 0;
	bool done_needs_import = false;
	for (int i = 0; i < snap.job_count; i++) {
		const abs_download_job_t *job = &snap.jobs[i];
		if (!strcmp(job->kind, ABS_DL_KIND_BOOK) && job->state != ABS_DL_DONE &&
			job->state != ABS_DL_FAILED && job->state != ABS_DL_CANCELLED)
			pending++;
		if (job->state == ABS_DL_DONE && job->index_pending) done_needs_import = true;
	}
	downloads_badge = pending;
	abs_download_snapshot_release(&snap);

	if (!done_needs_import || audiobookdb_scan_running()) return;
	const char *root = config->sd_root_path;
	char scan_root[1024];
	if (root && root[0] &&
		(size_t)snprintf(scan_root, sizeof(scan_root), "%s/%s", root, AUDIOBOOKDB_FOLDER) <
			sizeof(scan_root)) {
		// §8.5 line 587: the per-job completion's follow-up scan. Failures
		// keep every row importable: the coordinator runs again at the next
		// completed scan, whichever path starts it.
		audiobookdb_scan_start(scan_root);
	}
}

static void pod_watch_download(void);

static void queue_watch_cb(lv_timer_t *timer) {
	(void)timer;
	// One mutex-brief engine bit per tick; the snapshot observation only
	// happens at a busy/idle crossing or right after this page enqueued.
	bool busy_now = abs_download_busy();
	if (busy_now != queue_watch_busy || downloads_badge_dirty) {
		queue_watch_busy = busy_now;
		queue_watch_observe();
	}
	pod_watch_download();
}

// The "Downloads" row: the queue is card-local durable intent (§8.1), not a
// remote view — it opens whatever the browse job state is.
static void open_downloads_cb(lv_event_t *e) {
	(void)e;
	audiobookshelfqueue_open();
}

static void open_podcast_queue_cb(lv_event_t *e) {
	(void)e;
	audiobookshelfqueue_open_podcasts();
}

// The libraries view, the root of the chain: the profile row on top, one
// Downloads row, then one row per book library.
static void draw_libraries(void) {
	lv_obj_set_hidden(pod_bulk_button, true);
	settingsrow_title_corner_slots(page_title, config, 0);
	view = VIEW_LIBRARIES;
	books_list = NULL;
	lv_label_set_text(page_title, tr("audiobookshelf"));
	lv_obj_clean(content);

	// §11.4: the current profile is the page's top row and opens the picker --
	// which also holds the Add row, so a store with no profiles yet leads there
	// too (through "Add a server") instead of the retired setup screen. While
	// no profile is active (0.5.0 store, migration window) the value keeps its
	// old meaning: the legacy server display.
	char label[ABS_SERVER_MAX];
	bool have_active = abs_profiles_active(NULL, 0);
	lv_obj_t *server_value = NULL;
	settingsrow_add(content, have_active ? "audiobookshelf_profile" : "audiobookshelf_server",
					&server_value, open_profiles_cb, NULL);
	top_row_label(label, sizeof(label));
	if (server_value) {
		lv_label_set_text(server_value, label);
		lv_label_set_long_mode(server_value, LV_LABEL_LONG_DOT);
		lv_obj_set_width(server_value, lv_pct(52));
		lv_obj_set_height(server_value, lv_font_get_line_height(&font_ui_20));
		lv_obj_set_style_text_font(server_value, &font_ui_20, 0);
	}

	// The queue is card-local and opens without a connection.
	lv_obj_t *badge_value = NULL;
	settingsrow_add(content, "abs_book_downloads", &badge_value, open_downloads_cb, NULL);
	if (badge_value) {
		lv_label_set_long_mode(badge_value, LV_LABEL_LONG_DOT);
		lv_obj_set_width(badge_value, lv_pct(16));
		lv_obj_set_height(badge_value, lv_font_get_line_height(&font_ui_20));
		lv_obj_set_style_text_font(badge_value, &font_ui_20, 0);
		if (downloads_badge > 0) {
			char badge[16];
			snprintf(badge, sizeof(badge), "%d", downloads_badge);
			lv_label_set_text(badge_value, badge);
		} else {
			lv_obj_set_hidden(badge_value, true);
		}
	}

	settingsrow_action(content, "abs_podcast_downloads", pod_downloads_cb, NULL);
	if (!audiobookshelf_configured()) {
		show_note("audiobookshelf_setup_note");
		return;
	}
	if (library_count == 0) {
		show_note(wifi_connected() ? "audiobookshelf_no_libraries" : "enable_wi_fi_first");
		return;
	}
	const char *types[] = {"book", "podcast"};
	const char *labels[] = {"audiobooks", "podcasts"};
	for (int group = 0; group < 2; group++) {
		bool heading = false;
		for (int i = 0; i < library_count; i++) {
			if (strcmp(libraries[i].media_type, types[group])) continue;
			if (!heading) { settingsrow_heading(content, labels[group]); heading = true; }
			lv_obj_t *row = settingsrow_add(content, libraries[i].name, NULL, library_clicked_cb, (void *)(intptr_t)i);
			settingsrow_name_lines(row, 2);
		}
	}
	if (!wifi_connected()) show_note("enable_wi_fi_first");
}

// A new library starts on the first unfiltered page.
static bool browse_query_reset(void) {
	return abs_browse_query_init(&browse_query, library_id, ABS_SORT_TITLE,
								 ABS_FILTER_NONE, NULL, 0,
								 abs_browse_query_default_desc(ABS_SORT_TITLE));
}

static void library_clicked_cb(lv_event_t *e) {
	int index = (int)(intptr_t)lv_event_get_user_data(e);
	if (busy || index < 0 || index >= library_count) return;
	snprintf(library_id, sizeof(library_id), "%s", libraries[index].id);
	snprintf(library_name, sizeof(library_name), "%s", libraries[index].name);
	if (!strcmp(libraries[index].media_type, "podcast")) {
		clear_podcasts();
		view = VIEW_POD_HOME;
		draw_podcasts();
		return;
	}
	if (!wifi_connected()) { gui_notify_popup("enable_wi_fi_first"); return; }
	if (!browse_query_reset()) return;
	filter_title[0] = '\0';
	free(home);
	home = NULL;
	job_t job = {.kind = JOB_HOME};
	snprintf(job.id, sizeof(job.id), "%s", library_id);
	abs_profiles_active(job.profile_id, sizeof(job.profile_id));
	draw_home();
	run_loading(&job);
	// search_query follows the query's completion: the browse publish clears
	// it under job_lock, so the GUI never races the worker on that string.
}

static void page_nav_cb(lv_event_t *e) {
	int page = (int)(intptr_t)lv_event_get_user_data(e);
	if (page < 0 || busy) return;
	// Paging keeps the exact query otherwise; only the page moves. The
	// next/previous rows are built from the response's real total, never from
	// a hard-coded page count (§10.2).
	abs_browse_query_t query = browse_query;
	query.page = page;
	browse_query = query;
	job_t job = {.kind = JOB_BROWSE, .query = query};
	run_loading(&job);
}

// A confirmed book download opens its unique durable queue job.
static void begin_download(void *user) {
	(void)user;
	if (!selected_id[0] || busy) return;

	char active_id[ABS_PROFILE_ID_MAX];
	abs_profile_t profiles[ABS_PROFILE_MAX];
	if (!abs_profiles_active(active_id, sizeof(active_id)) || abs_profiles_list(profiles, ABS_PROFILE_MAX) < 1) {
		gui_notify_popup(tr("audiobookshelf_not_configured"));
		return;
	}
	const abs_profile_t *profile = NULL;
	for (int i = 0; i < ABS_PROFILE_MAX; i++) {
		if (strcmp(profiles[i].id, active_id) == 0) {
			profile = &profiles[i];
			break;
		}
	}
	if (!profile || !profile->server[0]) {
		gui_notify_popup(tr("audiobookshelf_not_configured"));
		return;
	}

	// Item identity only (§9.2 line 693): the server refetches the expanded
	// book under its own auth snapshot when the worker runs the job. The
	// browse view's progress seeds the row's remote progress hint; the fetch
	// reconciles against the live server values anyway.
	double seeded_progress = -1;
	if (selected_finished && selected_duration > 0) seeded_progress = selected_duration;
	else if (selected_progress > 0) seeded_progress = selected_progress;
	abs_download_enqueue_t req = {
		.kind = ABS_DL_KIND_BOOK,
		.profile_id = profile->id,
		.server = profile->server, // the store's normalized URL, the sync identity
		.library_id = library_id,
		.item_id = selected_id,
		.episode_id = "",          // books have no episode id (§8.1)
		.title = selected_title,
		.destination = "",         // books: the identity fetch computes the §11.5 hash directory
		.remote_progress = seeded_progress,
		.remote_finished = selected_finished ? 1 : 0,
		.remote_updated_ms = 0,
	};
	long long job_id = 0;
	bool deduped = false;
	char error[ABS_DL_ERROR_MAX];
	if (!abs_download_enqueue_book(&req, &job_id, &deduped, error, sizeof(error))) {
		// Capacity, disarmed card, unusable database: all refusals happen
		// before any network activity (§8.1), with the engine's English
		// reason. The detail row the confirm came out of stays put.
		gui_notify_popup(error[0] ? error : tr("audiobookshelf_request_failed"));
		return;
	}
	// One-item queue or dedup: either way the queue view shows the book's
	// row — the old modal's start-of-download moment, now persistent.
	downloads_badge_dirty = true;
	audiobookshelfqueue_open();
}

static void begin_link(void *user) {
	(void)user;
	if (!selected_id[0] || !selected_local_book[0] || busy) return;
	job_t job = {.kind = JOB_LINK};
	snprintf(job.id, sizeof(job.id), "%s", selected_id);
	snprintf(job.path, sizeof(job.path), "%s", selected_local_book);
	run_loading(&job);
}

// ---------------------------------------------------------------------------
// The §9.2 detail flow. The tapped row's decision tree (the whole-catalog
// local match and its three outcomes) moved off the LVGL thread into
// JOB_DETAIL: the page here only copies the identity and opens the detail
// screen; the worker fetches the expanded model, then scans the catalog on
// the fresh item, and the immutable generation check hands both over.
// ---------------------------------------------------------------------------

// Back from the detail redraws the books view the tap left: the retained
// page IS the last request's generation (§10.2), so the same library, query,
// sort/filter and page come back without a request, and the scroll offset
// rides with the redraw.
static bool detail_return;
static int detail_scroll_y;

// The detail screen's refill: the single submission path for JOB_DETAIL
// (first open and every re-entry without a model). Skipping while busy is
// safe -- a fetch already in flight for this open posts its completion.
static void detail_request_cb(void *user) {
	(void)user;
	pthread_mutex_lock(&job_lock);
	bool in_flight = busy;
	pthread_mutex_unlock(&job_lock);
	if (in_flight) return;
	if (!audiobookshelf_configured()) {
		// §9.2: metadata failure leaves Back available and shows a sanitized
		// error -- these two states are the pre-fetch shapes of that rule.
		audiobookshelfdetail_receive_t fail = {.detail = NULL, .error = tr("audiobookshelf_not_configured")};
		audiobookshelfdetail_receive(&fail);
		return;
	}
	if (!wifi_connected()) {
		audiobookshelfdetail_receive_t fail = {.detail = NULL, .error = tr("enable_wi_fi_first")};
		audiobookshelfdetail_receive(&fail);
		return;
	}
	job_t job = {.kind = JOB_DETAIL};
	if (!audiobookshelfdetail_identity(job.profile_id, sizeof(job.profile_id),
									   job.library_id, sizeof(job.library_id),
									   job.id, sizeof(job.id),
									   job.title, sizeof(job.title)))
		return;
	run_loading(&job);
}

// The detail screen's three actions, all owned by this page: the identity
// they need is in this file's statics, refreshed by the worker's completion.
static void detail_play_started(void) {
	// Close the detail first so dismissing Now Playing returns to the book list.
	back_btn_cb(NULL);
	switch_screen(player_screen);
}

static void detail_action_play(void *user) {
	(void)user;
	if (busy || !selected_local_book[0]) return;
	audiobooks_play_resume(selected_local_book, detail_play_started);
}

static void detail_action_link(void *user) {
	(void)user;
	begin_link(NULL);
}

static void detail_action_queue(void *user) {
	(void)user;
	// §9.2: the queue gets item identity only. The detail model was never
	// the queue's to use -- the enqueue below carries strings and scalars,
	// and the detail's object dies with the screen unload that this open of
	// the queue screen causes.
	begin_download(NULL);
}

// A row of the book list was tapped: copy the identity values out of the
// owned page, then open the detail. The §11.5 decision tree this used to
// run synchronously on the LVGL thread (a walk of the whole catalog with
// per-row tag reads) now runs in the worker after the metadata fetch (§9.2).
static void open_book_item(const audiobookshelf_item_t *item) {
	if (busy || !item || !item->id[0]) return;
	detail_from_home = view == VIEW_HOME;
	snprintf(selected_id, sizeof(selected_id), "%s", item->id);
	snprintf(selected_title, sizeof(selected_title), "%s", item->title);
	selected_local_book[0] = '\0';
	// The identity seed for the detail's actions (§8.1 line 693): values
	// copied out of the owned page, never an index into it.
	selected_progress = item->progress;
	selected_finished = item->finished;
	selected_duration = item->duration;
	// §9.2: back from the detail restores this exact books view, scroll
	// included -- captured before the screen switch takes it away.
	detail_return = true;
	detail_scroll_y = (int)lv_obj_get_scroll_y(content);
	char active_profile[ABS_PROFILE_ID_MAX] = "";
	char active_library[ABS_ID_MAX] = "";
	abs_profiles_active(active_profile, sizeof(active_profile));
	snprintf(active_library, sizeof(active_library), "%s", library_id);
	audiobookshelfdetail_open(active_profile, active_library, selected_id, selected_title);
}

static void item_click_cb(void *user, int index, lv_obj_t *row) {
	(void)user;
	(void)row;
	if (page_items && index >= 0 && index < page_count) open_book_item(&page_items[index]);
}

static void home_book_clicked(lv_event_t *e) {
	int index = (int)(intptr_t)lv_event_get_user_data(e);
	if (!home || view != VIEW_HOME) return;
	int row = index / ABS_HOME_PER_SHELF, col = index % ABS_HOME_PER_SHELF;
	if (row < 2 && col < home->counts[row]) open_book_item(&home->items[row][col]);
}

static void home_cover_delete(lv_event_t *e) {
	cover_image_t *image = lv_event_get_user_data(e);
	cover_free(image);
	free(image);
}

static void draw_home(void) {
	view = VIEW_HOME;
	books_list = NULL;
	lv_obj_clean(content);
	lv_label_set_text(page_title, library_name);
	settingsrow_action(content, "audiobookshelf_all_books", all_books_cb, NULL);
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
			lv_obj_add_event_cb(card, home_book_clicked, LV_EVENT_CLICKED, (void *)(intptr_t)(row * ABS_HOME_PER_SHELF + i));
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

// ---------------------------------------------------------------------------
// Sort / Filter controls (§10.2): the toolbar becomes Search / Sort / Filter.
// Authors and Series live inside Filter next to Genres and Tags, preserving
// their group-list navigation, so the 480-pixel screen keeps three buttons.
// ---------------------------------------------------------------------------

static void sort_picked(void *user) {
	abs_browse_sort_t sort = (abs_browse_sort_t)(intptr_t)user;
	if (busy || !library_id[0]) return;
	// A sort change resets the page (§10.2) and takes that sort's §10.1
	// default direction (only "recently added" opens newest-first).
	abs_browse_query_t query;
	if (!abs_browse_query_init(&query, library_id, sort, browse_query.filter,
							   browse_query.filter_value, 0,
							   abs_browse_query_default_desc(sort)))
		return; // out-of-range or series-position without its filter: refuse
	browse_query = query;
	job_t job = {.kind = JOB_BROWSE, .query = query};
	run_loading(&job);
}

static void sort_flip_cb(void *user) {
	(void)user;
	if (busy || !library_id[0]) return;
	// A direction change resets the page (§10.2) and changes nothing else.
	abs_browse_query_t query = browse_query;
	query.page = 0;
	query.descending = !query.descending;
	browse_query = query;
	job_t job = {.kind = JOB_BROWSE, .query = query};
	run_loading(&job);
}

// The sort popover: one entry per available sort field (series order exists
// only under its series filter, §10.1) plus the direction toggle. The checked
// row is the current field. In search mode the control is disabled with a
// clear note: server search has no sort contract, and locally sorting a
// sample must never claim to reorder the server's matches (§10.1).
static void sort_menu_cb(lv_event_t *e) {
	if (busy) return;
	if (search_query[0]) {
		toast_plain("audiobookshelf_search_sort_note");
		return;
	}
	if (!library_id[0]) return;
	popover_item_t items[8];
	int n = 0;
	items[n++] = (popover_item_t){tr("audiobookshelf_sort_title"), sort_picked,
								  (void *)(intptr_t)ABS_SORT_TITLE, browse_query.sort == ABS_SORT_TITLE};
	items[n++] = (popover_item_t){tr("audiobookshelf_sort_author"), sort_picked,
								  (void *)(intptr_t)ABS_SORT_AUTHOR, browse_query.sort == ABS_SORT_AUTHOR};
	items[n++] = (popover_item_t){tr("audiobookshelf_sort_added"), sort_picked,
								  (void *)(intptr_t)ABS_SORT_ADDED_AT, browse_query.sort == ABS_SORT_ADDED_AT};
	items[n++] = (popover_item_t){tr("audiobookshelf_sort_duration"), sort_picked,
								  (void *)(intptr_t)ABS_SORT_DURATION, browse_query.sort == ABS_SORT_DURATION};
	if (browse_query.filter == ABS_FILTER_SERIES)
		items[n++] = (popover_item_t){tr("audiobookshelf_sort_series_order"), sort_picked,
									  (void *)(intptr_t)ABS_SORT_SERIES_POSITION,
									  browse_query.sort == ABS_SORT_SERIES_POSITION};
	items[n++] = (popover_item_t){tr(browse_query.descending ? "audiobookshelf_sort_descending"
															 : "audiobookshelf_sort_ascending"),
								  sort_flip_cb, NULL, false};
	popover_show(lv_event_get_current_target(e), items, n);
}

// The Filter button: the four group kinds live on a settingsrow page view,
// keeping the flow to the group lists consistent. Same search-mode rule as
// sort: a filter on a search sample would lie about its scope.
static void filter_menu_cb(lv_event_t *e) {
	(void)e;
	if (busy) return;
	if (search_query[0]) {
		toast_plain("audiobookshelf_search_sort_note");
		return;
	}
	draw_filters();
}

// Applies one group choice as the active filter (§10.1: one filter at a
// time): author/series take the object id, genre/tag the UTF-8 string itself.
// A series selection opens with the series-position order (§10.1: its only
// meaningful default); any other group leaves a series-position sort behind.
// The page resets to zero, as every filter change does (§10.2).
static void apply_filter(abs_browse_filter_t kind, const char *value, const char *title) {
	if (busy || !library_id[0] || !value || !value[0]) return;
	abs_browse_sort_t sort = browse_query.sort;
	bool descending = browse_query.descending;
	if (kind == ABS_FILTER_SERIES) {
		sort = ABS_SORT_SERIES_POSITION;
		descending = abs_browse_query_default_desc(ABS_SORT_SERIES_POSITION);
	} else if (sort == ABS_SORT_SERIES_POSITION) {
		sort = ABS_SORT_TITLE;
		descending = abs_browse_query_default_desc(ABS_SORT_TITLE);
	}
	abs_browse_query_t query;
	if (!abs_browse_query_init(&query, library_id, sort, kind, value, 0, descending)) return;
	browse_query = query;
	snprintf(filter_title, sizeof(filter_title), "%s", title);
	job_t job = {.kind = JOB_BROWSE, .query = query};
	run_loading(&job);
}

static void in_progress_cb(lv_event_t *e) {
	(void)e;
	apply_filter(ABS_FILTER_PROGRESS, "audio-in-progress", tr("podcast_continue_listening"));
}

// The groups list (authors, series, genres, tags) for one kind: the whole
// bounded projection is fetched once and shown in ABS_GROUP_UI_PAGE_LIMIT
// client pages (§10.2), so page flips never touch the network.
static void request_group_kind(abs_browse_filter_t kind) {
	job_t job = {.kind = JOB_GROUPS, .group = kind};
	snprintf(job.id, sizeof(job.id), "%s", library_id);
	run_loading(&job);
}

static void open_filter_kind_cb(lv_event_t *e) {
	abs_browse_filter_t kind = (abs_browse_filter_t)(intptr_t)lv_event_get_user_data(e);
	if (busy || !library_id[0]) return;
	request_group_kind(kind);
}

// "All books" -- the exit from both search mode and an active filter. The
// browse query keeps its sort (a series-position sort falls back to title
// without its series filter), the filter drops, and the page resets (§10.2).
static void all_books_cb(lv_event_t *e) {
	(void)e;
	if (busy || !library_id[0]) return;
	filter_title[0] = '\0';
	abs_browse_sort_t sort = browse_query.sort;
	if (sort == ABS_SORT_SERIES_POSITION) sort = ABS_SORT_TITLE;
	abs_browse_query_t query;
	if (!abs_browse_query_init(&query, library_id, sort, ABS_FILTER_NONE, NULL, 0,
							   browse_query.descending))
		return;
	browse_query = query;
	job_t job = {.kind = JOB_BROWSE, .query = query};
	run_loading(&job);
	// search_query follows the query's completion: the browse publish clears
	// it under job_lock, so the GUI never races the worker on that string.
}

// The values of one group (§10.2). Author/series filter by object id,
// genre/tag by the string itself; the display name is what the books view
// notes. The page resets (apply_filter), as every filter change does.
static void group_click_cb(void *user, int index, lv_obj_t *row) {
	(void)user;
	(void)row;
	if (busy || !groups || index < 0) return;
	int absolute = group_page * ABS_GROUP_UI_PAGE_LIMIT + index;
	if (absolute >= group_count) return;
	// §10.2: a value that does not fit the 256-byte query contract is never
	// silently truncated into a working-looking but wrong filter -- it stays
	// visible, refuses the tap, and the count above the list explains why.
	if (groups[absolute].oversized) {
		toast_plain("audiobookshelf_filter_oversized");
		return;
	}
	apply_filter(group_kind,
				 groups[absolute].id[0] ? groups[absolute].id : groups[absolute].name,
				 groups[absolute].name);
}

// Group paging moves within the one projection; no request is made (§10.2).
static void group_page_cb(lv_event_t *e) {
	if (busy) return;
	group_page = (int)(intptr_t)lv_event_get_user_data(e);
	if (group_page < 0) group_page = 0;
	draw_groups();
}

// Row refill for the group list: single-line name rows.
static void group_row_bind(void *user, int index, char *title, size_t title_size,
						   char *subtitle, size_t subtitle_size) {
	(void)user;
	if (subtitle_size) subtitle[0] = '\0';
	if (!groups || index < 0) {
		if (title_size) title[0] = '\0';
		return;
	}
	int absolute = group_page * ABS_GROUP_UI_PAGE_LIMIT + index;
	if (absolute >= group_count) {
		if (title_size) title[0] = '\0';
		return;
	}
	snprintf(title, title_size, "%s", groups[absolute].name);
}

// The group values view: the bounded projection in client pages, with the
// §10.2 truncation and oversized-value warnings when they apply.
static void draw_groups(void) {
	view = VIEW_GROUPS;
	static const char *const titles[] = {
		[ABS_FILTER_AUTHOR] = "audiobookshelf_filter_authors",
		[ABS_FILTER_SERIES] = "audiobookshelf_filter_series",
		[ABS_FILTER_GENRE] = "audiobookshelf_filter_genres",
		[ABS_FILTER_TAG] = "audiobookshelf_filter_tags",
	};
	lv_label_set_text(page_title, tr(group_kind >= ABS_FILTER_AUTHOR && group_kind <= ABS_FILTER_TAG
										? titles[group_kind] : "audiobookshelf"));
	books_list = NULL;
	lv_obj_clean(content);

	int first = group_page * ABS_GROUP_UI_PAGE_LIMIT;
	int window = groups && first < group_count ? group_count - first : 0;
	if (window > ABS_GROUP_UI_PAGE_LIMIT) window = ABS_GROUP_UI_PAGE_LIMIT;

	if (group_truncated)
		show_note("audiobookshelf_filter_truncated");
	if (group_oversized > 0) {
		char note[160];
		snprintf(note, sizeof(note), tr("audiobookshelf_filter_oversized_count"), group_oversized);
		show_note_text(note);
	}

	abs_list_config_t cfg = {
		.parent = content,
		.row_height = 100,
		.row_gap = 8,
		.bind = group_row_bind,
		.click = group_click_cb,
		.user = NULL,
	};
	books_list = abs_list_create(&cfg);
	if (!books_list) return;
	abs_list_set_count(books_list, window);
	if (window == 0 && !group_truncated && group_oversized == 0)
		abs_list_note(books_list, tr("audiobookshelf_group_none"));

	if (window > 0) {
		if (first > 0) settingsrow_action(content, "audiobookshelf_previous_page", group_page_cb,
										  (void *)(intptr_t)(group_page - 1));
		if (first + window < group_count)
			settingsrow_action(content, "audiobookshelf_next_page", group_page_cb,
							   (void *)(intptr_t)(group_page + 1));
	}
}

// The filter kinds view: Authors and Series preserved next to the genre and
// tag groups (§10.2), with a direct exit while a filter is active.
static void draw_filters(void) {
	view = VIEW_FILTERS;
	books_list = NULL;
	lv_obj_clean(content);
	if (browse_query.filter != ABS_FILTER_NONE)
		settingsrow_action(content, "audiobookshelf_all_books", all_books_cb, NULL);
	static const abs_browse_filter_t kinds[] = {
		ABS_FILTER_AUTHOR, ABS_FILTER_SERIES, ABS_FILTER_GENRE, ABS_FILTER_TAG,
	};
	static const char *const labels[] = {
		"audiobookshelf_filter_authors", "audiobookshelf_filter_series",
		"audiobookshelf_filter_genres", "audiobookshelf_filter_tags",
	};
	for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
		settingsrow_add(content, labels[i], NULL, open_filter_kind_cb, (void *)(intptr_t)kinds[i]);
	settingsrow_action(content, "podcast_continue_listening", in_progress_cb, NULL);
}

// Row refill for the books list: title over the author (with a progress
// percentage when the server shows a part-way position). The pooled renderer
// only knows indexes.
static void book_row_bind(void *user, int index, char *title, size_t title_size,
						  char *subtitle, size_t subtitle_size) {
	(void)user;
	if (!page_items || index < 0 || index >= page_count) {
		if (title_size) title[0] = '\0';
		if (subtitle_size) subtitle[0] = '\0';
		return;
	}
	const audiobookshelf_item_t *item = &page_items[index];
	snprintf(title, title_size, "%s", item->title);
	if (item->progress > 0 && !item->finished && item->duration > 0)
		snprintf(subtitle, subtitle_size, "%s  %.0f%%", item->author,
				 item->progress * 100.0 / item->duration);
	else snprintf(subtitle, subtitle_size, "%s", item->author);
}

static void open_search_cb(lv_event_t *e) {
	(void)e;
	if (busy) return;
	lv_textarea_set_text(search_field, view == VIEW_POD_SHOWS ? pod_search : search_query);
	keyboard_reset(search_keyboard);
	returning_from_search = true;
	switch_screen(search_screen);
}

// Search results keep the server's own order (§10.1: ABS does not document a
// relevance contract, so the display never re-sorts them locally). The
// truthful copy distinguishes an honest 100-hit ceiling (no 101st probe) from
// a proven "more than 100 matches"; those notes are drawn in draw_books().
static void search_accept_cb(lv_event_t *e) {
	(void)e;
	if (busy) return;
	char text[ABS_NAME_MAX];
	snprintf(text, sizeof(text), "%s", lv_textarea_get_text(search_field));
	char *start = text;
	while (isspace((unsigned char)*start)) start++;
	memmove(text, start, strlen(start) + 1);
	size_t len = strlen(text);
	while (len && isspace((unsigned char)text[len - 1])) text[--len] = '\0';
	back_btn_cb(NULL); // leave the search screen whichever way the search went
	if (view == VIEW_POD_SHOWS) {
		snprintf(pod_search, sizeof(pod_search), "%s", text);
		pod_page = 0;
		pod_error = false;
		job_t job = {.kind = JOB_POD_SHOWS};
		snprintf(job.id, sizeof(job.id), "%s", library_id);
		snprintf(job.text, sizeof(job.text), "%s", pod_search);
		abs_profiles_active(job.profile_id, sizeof(job.profile_id));
		pod_retry = job;
		run_loading(&job);
		return;
	}
	if (!len) {
		// §10.1: an empty search still returns to ordinary items, with the
		// page reset a search change carries (§10.2).
		all_books_cb(NULL);
		return;
	}
	job_t job = {.kind = JOB_SEARCH};
	snprintf(job.id, sizeof(job.id), "%s", library_id);
	snprintf(job.text, sizeof(job.text), "%s", text);
	run_loading(&job);
	// search_query flips only with real results (publish_page under job_lock),
	// so a failed search leaves the previous view standing; the browse query
	// keeps its sort and filter for the "All books" exit.
}

// The books view: ordinary browse pages carry the Search/Sort/Filter toolbar,
// server pagination and, with an active filter, its name and a direct exit.
// Search results name the search, carry no pagination and no sort/filter
// application -- the same toolbar refuses to act on a sample of the server's
// matches, instead pointing out that these controls belong to the library
// list (§10.1).
static void draw_books(void) {
	view = VIEW_ITEMS;
	lv_label_set_text(page_title, library_name[0] ? library_name : tr("audiobookshelf"));
	books_list = NULL;
	lv_obj_clean(content);

	lv_obj_t *toolbar = lv_obj_create(content);
	lv_obj_set_size(toolbar, lv_pct(100), 64);
	lv_obj_set_style_pad_all(toolbar, 0, 0);
	lv_obj_set_style_border_width(toolbar, 0, 0);
	lv_obj_set_style_bg_opa(toolbar, LV_OPA_TRANSP, 0);
	lv_obj_set_flex_flow(toolbar, LV_FLEX_FLOW_ROW);
	lv_obj_set_scrollable(toolbar, false);
	static const char *const toolbar_labels[] = {
		"search", "audiobookshelf_sort", "audiobookshelf_filter",
	};
	for (int i = 0; i < 3; i++) {
		lv_obj_t *button = lv_btn_create(toolbar);
		lv_obj_set_height(button, 60);
		lv_obj_set_flex_grow(button, 1);
		lv_obj_add_style(button, &theme_style_card, 0);
		lv_obj_add_style(button, &theme_style_card_pressed, LV_STATE_PRESSED);
		if (i == 0) lv_obj_add_event_cb(button, open_search_cb, LV_EVENT_CLICKED, NULL);
		else if (i == 1) lv_obj_add_event_cb(button, sort_menu_cb, LV_EVENT_CLICKED, NULL);
		else lv_obj_add_event_cb(button, filter_menu_cb, LV_EVENT_CLICKED, NULL);
		lv_obj_t *label = lv_label_create(button);
		lv_label_set_text(label, tr(toolbar_labels[i]));
		lv_obj_add_style(label, &theme_style_text, 0);
		lv_obj_set_style_text_font(label, &font_ui_18, 0);
		lv_obj_center(label);
	}

	bool searching = search_query[0] != '\0';
	if (searching) {
		show_note_text(search_query);
		if (search_overflow) show_note("audiobookshelf_search_overflow");
		else if (page_count >= ABS_SEARCH_DISPLAY_LIMIT) show_note("audiobookshelf_search_ceiling");
		settingsrow_action(content, "audiobookshelf_all_books", all_books_cb, NULL);
	} else if (browse_query.filter != ABS_FILTER_NONE && filter_title[0]) {
		show_note_text(filter_title);
		settingsrow_action(content, "audiobookshelf_all_books", all_books_cb, NULL);
	}

	// Pool rows bound to the published page: 40-item browse pages and 100-item
	// search results both render through the same twelve rows (§10.2).
	abs_list_config_t cfg = {
		.parent = content,
		.row_height = 112,
		.row_gap = 8,
		.bind = book_row_bind,
		.click = item_click_cb,
		.user = NULL,
	};
	books_list = abs_list_create(&cfg);
	if (!books_list) return;
	abs_list_set_count(books_list, page_count);
	if (page_count == 0) {
		// An empty page is a state of its own (§10.2), distinct from a failed
		// request -- a failed request pops, an empty one notes.
		abs_list_note(books_list, tr(searching ? "audiobookshelf_search_none"
											   : "audiobookshelf_no_books"));
	}

	if (!searching && page_count > 0) {
		if (browse_query.page > 0) settingsrow_action(content, "audiobookshelf_previous_page", page_nav_cb,
													  (void *)(intptr_t)(browse_query.page - 1));
		if ((browse_query.page + 1) * ABS_BROWSE_PAGE_LIMIT < (uint32_t)page_total)
			settingsrow_action(content, "audiobookshelf_next_page", page_nav_cb,
							   (void *)(intptr_t)(browse_query.page + 1));
	}
}

static void clear_podcasts(void) {
	http_op_cancel(&pod_show_op);
	free(pod_shows);
	free(pod_episodes);
	free(pod_detail);
	pod_shows = NULL;
	pod_episodes = NULL;
	pod_detail = NULL;
	pod_show_count = pod_episode_count = pod_page = pod_show_page = 0;
	pod_show_scroll = pod_episode_scroll = 0;
	pod_show_states = pod_download_states = ABS_EP_ALL;
	pod_show_id[0] = pod_show_name[0] = pod_search[0] = pod_detail_title[0] = '\0';
	pod_more = pod_error = false;
	pod_local_path[0] = pod_cover_path[0] = '\0';
	pod_list_server[0] = pod_list_owner[0] = '\0';
	pod_list = NULL;
	free(pod_removal.episodes);
	pod_removal = (abs_episode_removal_t){0};
	pod_downloads_page = 0;
	memset(&pod_identity, 0, sizeof(pod_identity));
	pod_played = false;
}

static void request_podcast(job_kind_t kind, int page, const char *episode) {
	job_t job = {.kind = kind, .page = page, .podcast_filter = pod_latest_filter, .podcast_order = pod_show_by_date ? (pod_show_desc ? 1 : -1) : (pod_show_desc ? 2 : 0)};
	job.podcast_download_states = pod_download_states;
	job.pod_local_only = view == VIEW_POD_DOWNLOADS || view == VIEW_POD_LOCAL_SHOW ||
		(view == VIEW_POD_DETAIL && pod_detail_from == VIEW_POD_LOCAL_SHOW);
	snprintf(job.id, sizeof(job.id), "%s", kind == JOB_POD_EPISODES || kind >= JOB_POD_LOCAL_SHOW
		? pod_show_id : library_id);
	snprintf(job.text, sizeof(job.text), "%s", kind == JOB_POD_SHOWS ? pod_search : "");
	snprintf(job.library_id, sizeof(job.library_id), "%s", library_id);
	if (episode) snprintf(job.episode_id, sizeof(job.episode_id), "%s", episode);
	if (pod_detail) snprintf(job.title, sizeof(job.title), "%s", pod_detail->title);
	if (kind == JOB_POD_REMOVE || kind == JOB_POD_PLAY) {
		device_state_t state;
		device_state_get(&state);
		if (kind != JOB_POD_REMOVE || !abs_episode_playback_local_in_use(state.current_file, job.path, sizeof(job.path)))
			snprintf(job.path, sizeof(job.path), "%s", state.current_file);
	}
	abs_profiles_active(job.profile_id, sizeof(job.profile_id));
	pod_retry = job;
	pod_error = false;
	size_t row_size = pod_cache_row_size(kind);
	if (row_size) {
		abs_nav_key_t key = pod_key(&job);
		abs_nav_page_t cached;
		pthread_mutex_lock(&job_lock);
		bool online = wifi_connected();
		if (!online) { browse_generation++; have_pending = false; http_op_cancel(&pod_show_op); }
		bool hit = abs_nav_cache_get(&key, row_size, &cached);
		pthread_mutex_unlock(&job_lock);
		if (hit) {
			if (kind == JOB_POD_SHOWS) { free(pod_shows); pod_shows = cached.rows; pod_show_count = cached.count; }
			else { free(pod_episodes); pod_episodes = cached.rows; pod_episode_count = cached.count; }
			if (kind == JOB_POD_EPISODES) abs_episode_sort(pod_episodes, pod_episode_count, pod_episode_sort);
			strcpy(pod_list_server, cached.server); strcpy(pod_list_owner, cached.owner);
			pod_more = cached.more;
			pod_page = page;
			draw_podcasts();
			if (online) { job.background = true; submit(&job); }
			return;
		}
		if (!online) {
			pod_error = true;
			snprintf(pod_error_text, sizeof(pod_error_text), "%s", tr("podcast_offline_no_wifi"));
			draw_podcasts();
			return;
		}
	}
	run_loading(&job);
	draw_podcasts();
}

static void pod_open_cb(lv_event_t *e) {
	if (busy) return;
	bool latest = (bool)(intptr_t)lv_event_get_user_data(e);
	view = latest ? VIEW_POD_LATEST : VIEW_POD_SHOWS;
	pod_page = 0;
	pod_search[0] = '\0';
	request_podcast(latest ? JOB_POD_LATEST : JOB_POD_SHOWS, 0, NULL);
}

static void pod_downloads_cb(lv_event_t *e) {
	(void)e;
	if (busy) return;
	clear_podcasts();
	view = VIEW_POD_DOWNLOADS;
	request_podcast(JOB_POD_DOWNLOADS, 0, NULL);
}

static void pod_enqueue_cb(lv_event_t *e) {
	(void)e;
	if (busy || !pod_detail) return;
	request_podcast(JOB_POD_ENQUEUE, pod_page, pod_detail->episode_id);
}

static void pod_remove_cb(lv_event_t *e) {
	(void)e;
	if (busy || !pod_detail || !pod_local_path[0]) return;
	request_podcast(JOB_POD_REMOVE, pod_page, pod_detail->episode_id);
}

static void pod_play_cb(lv_event_t *e) {
	(void)e;
	if (busy || !pod_detail) return;
	device_state_remember_flush();
	request_podcast(JOB_POD_PLAY, pod_page, pod_detail->episode_id);
}

static void pod_play_next_cb(lv_event_t *e) {
	if (busy || view != VIEW_POD_EPISODES) return;
	bool oldest = (bool)(intptr_t)lv_event_get_user_data(e);
	int picks[2];
	int count = abs_episode_next_pair(pod_episodes, pod_episode_count, oldest, picks);
	if (!count) { gui_notify_popup("abs_podcast_no_unfinished"); return; }
	const abs_episode_row_t *first = &pod_episodes[picks[0]];
	job_t job = {.kind = JOB_POD_PLAY, .page = pod_page, .pod_keep_playing = true};
	snprintf(job.id, sizeof(job.id), "%s", first->show_id);
	snprintf(job.episode_id, sizeof(job.episode_id), "%s", first->episode_id);
	snprintf(job.title, sizeof(job.title), "%s", first->title);
	snprintf(job.library_id, sizeof(job.library_id), "%s", library_id);
	if (count > 1) {
		const abs_episode_row_t *next = &pod_episodes[picks[1]];
		snprintf(job.next_episode_id, sizeof(job.next_episode_id), "%s", next->episode_id);
		snprintf(job.next_title, sizeof(job.next_title), "%s", next->title);
	}
	device_state_remember_flush();
	audio_get_current_file(job.path, sizeof(job.path));
	abs_profiles_active(job.profile_id, sizeof(job.profile_id));
	pod_retry = job;
	pod_error = false;
	run_loading(&job);
	draw_podcasts();
}

static void pod_progress_changed(const abs_episode_manifest_t *id, bool played) {
	bool detail_changed = false, row_changed = false, finished_changed = false;
	if (pod_detail && !strcmp(id->server, pod_identity.server) && !strcmp(id->owner, pod_identity.owner) &&
		!strcmp(id->show, pod_identity.show) && !strcmp(id->episode, pod_identity.episode)) {
		detail_changed = finished_changed = pod_played != played;
		pod_played = played;
	}
	if (!strcmp(id->server, pod_list_server) && !strcmp(id->owner, pod_list_owner)) {
		for (int i = 0; i < pod_episode_count; i++) {
			abs_episode_row_t *ep = &pod_episodes[i];
			if (strcmp(ep->show_id, id->show) || strcmp(ep->episode_id, id->episode)) continue;
			finished_changed |= ep->finished != played;
			row_changed = ep->finished != played || ep->in_progress;
			ep->finished = played;
			ep->in_progress = false;
			break;
		}
		if (finished_changed) for (int i = 0; i < pod_show_count; i++) {
			audiobookshelf_item_t *show = &pod_shows[i];
			if (strcmp(show->id, id->show) || show->unheard < 0) continue;
			if (played && show->unheard > 0) show->unheard--;
			if (!played && show->unheard < show->tracks) show->unheard++;
			break;
		}
	}
	if (!busy && !pod_error && lv_screen_active() == audiobookshelf_screen &&
		((view == VIEW_POD_DETAIL && detail_changed) || (view == VIEW_POD_SHOWS && finished_changed) ||
		 ((view == VIEW_POD_EPISODES || view == VIEW_POD_LATEST || view == VIEW_POD_LOCAL_SHOW) && row_changed))) {
		int scroll = lv_obj_get_scroll_y(content);
		draw_podcasts();
		lv_obj_scroll_to_y(content, scroll, LV_ANIM_OFF);
	}
}

void audiobookshelfpage_episode_finished(const abs_episode_manifest_t *id) { pod_progress_changed(id, true); }

static void pod_mark_cb(lv_event_t *e) {
	(void)e;
	if (busy || !pod_identity.owner[0]) return;
	bool played = !pod_played;
	if (abs_episode_mark(&pod_identity, played)) pod_progress_changed(&pod_identity, played);
	else gui_notify_popup("audiobookshelf_request_failed");
}

static void pod_retry_cb(lv_event_t *e) {
	(void)e;
	if (busy) return;
	pod_error = false;
	run_loading(&pod_retry);
	draw_podcasts();
}

static void pod_cancel_play_cb(lv_event_t *e) {
	(void)e;
	if (!busy || pod_retry.kind != JOB_POD_PLAY) return;
	pthread_mutex_lock(&job_lock);
	browse_generation++;
	http_op_cancel(&pod_show_op);
	pthread_mutex_unlock(&job_lock);
	abs_episode_stream_cancel();
	busy = false;
	draw_podcasts();
}

static void pod_page_cb(lv_event_t *e) {
	if (busy) return;
	int page = (int)(intptr_t)lv_event_get_user_data(e);
	if (view == VIEW_POD_EPISODES) {
		pod_page = page;
		draw_podcasts();
	} else request_podcast(view == VIEW_POD_SHOWS ? JOB_POD_SHOWS : view == VIEW_POD_DOWNLOADS
		? JOB_POD_DOWNLOADS : view == VIEW_POD_LOCAL_SHOW ? JOB_POD_LOCAL_SHOW : JOB_POD_LATEST, page, NULL);
	lv_obj_scroll_to_y(content, 0, LV_ANIM_OFF);
}

static int pod_project_rows(void) {
	unsigned states = view == VIEW_POD_EPISODES ? pod_show_states : ABS_EP_ALL;
	if (view == VIEW_POD_LATEST) states = pod_latest_filter == 2 ? ABS_EP_FINISHED : ABS_EP_UNPLAYED | ABS_EP_STARTED;
	int skip = view == VIEW_POD_EPISODES ? pod_page * ABS_PAGE_LIMIT : 0;
	bool reverse = view == VIEW_POD_EPISODES && (pod_episode_sort == ABS_EPISODE_TITLE ? pod_episode_desc : !pod_episode_desc);
	int count = abs_episode_project(pod_episodes, pod_episode_count, reverse,
		states, skip, pod_rows, ABS_PAGE_LIMIT);
	pod_visible = count > skip ? count - skip : 0;
	if (pod_visible > ABS_PAGE_LIMIT) pod_visible = ABS_PAGE_LIMIT;
	return count;
}

static const abs_episode_row_t *pod_row_at(int index) {
	return index >= 0 && index < pod_visible ? &pod_episodes[pod_rows[index]] : NULL;
}

static void pod_bulk_confirm(void *user) {
	(void)user;
	if (busy || (view != VIEW_POD_EPISODES && view != VIEW_POD_LATEST)) return;
	if (!wifi_connected()) { gui_notify_popup("podcast_offline_no_wifi"); return; }
	job_t job = {.kind = JOB_POD_BULK_DOWNLOAD};
	if (view == VIEW_POD_EPISODES) strcpy(job.id, pod_show_id);
	strcpy(job.library_id, library_id);
	abs_profiles_active(job.profile_id, sizeof(job.profile_id));
	run_loading(&job);
}

static void pod_bulk_cb(lv_event_t *e) {
	(void)e;
	if (busy || pod_error || (view != VIEW_POD_EPISODES && view != VIEW_POD_LATEST)) return;
	confirm_show("abs_podcast_bulk_download", view == VIEW_POD_EPISODES ? "abs_podcast_bulk_show" :
		"abs_podcast_bulk_latest", "download", pod_bulk_confirm, NULL);
}

static bool pod_has_download(const abs_episode_row_t *episode);

static void pod_row_download(void *user, int index, lv_obj_t *button) {
	(void)user; (void)button;
	const abs_episode_row_t *ep = pod_row_at(index);
	if (busy || !ep || pod_has_download(ep) || !wifi_connected()) return;
	job_t job = {.kind = JOB_POD_ENQUEUE, .page = pod_page};
	snprintf(job.id, sizeof(job.id), "%s", ep->show_id);
	snprintf(job.episode_id, sizeof(job.episode_id), "%s", ep->episode_id);
	snprintf(job.title, sizeof(job.title), "%s", ep->title);
	snprintf(job.library_id, sizeof(job.library_id), "%s", library_id);
	abs_profiles_active(job.profile_id, sizeof(job.profile_id));
	pod_retry = job;
	run_loading(&job);
}

static bool pod_has_download(const abs_episode_row_t *episode) {
	if (view == VIEW_POD_LOCAL_SHOW) return true;
	char path[SONIX_LINKED_PATH_MAX];
	return pod_list_owner[0] && abs_episode_download_path(pod_list_server, pod_list_owner,
		episode->show_id, episode->episode_id, NULL, path, sizeof(path));
}

static void pod_row_bind(void *user, int index, char *title, size_t title_size,
	char *subtitle, size_t subtitle_size) {
	(void)user;
	if (view == VIEW_POD_SHOWS) {
		if (index < 0 || index >= pod_show_count) return;
		snprintf(title, title_size, "%s", pod_shows[index].title);
		const audiobookshelf_item_t *show = &pod_shows[index];
		if (show->unheard >= 0) snprintf(subtitle, subtitle_size, "%d %s%s%s", show->unheard,
			tr("podcast_filter_unheard"), show->author[0] ? " · " : "", show->author);
		else snprintf(subtitle, subtitle_size, "%s", show->author);
		return;
	}
	const abs_episode_row_t *ep = pod_row_at(index);
	if (!ep) return;
	if (view == VIEW_POD_DOWNLOADS) {
		snprintf(title, title_size, "%s", ep->title[0] ? ep->title : tr("podcast_unknown_show"));
		return;
	}
	snprintf(title, title_size, "%s", ep->title[0] ? ep->title : ep->episode_id);
	char date[24] = "";
	if (ep->published_ms > 0) {
		time_t timestamp = (time_t)(ep->published_ms / 1000);
		struct tm tm;
		if ((long long)timestamp == ep->published_ms / 1000 && gmtime_r(&timestamp, &tm))
			strftime(date, sizeof(date), "%Y-%m-%d", &tm);
	}
	char time[24] = "";
	if (ep->duration > 0 && ep->duration < 86400. * 30) {
		long seconds = (long)ep->duration;
		snprintf(time, sizeof(time), "%ld:%02ld", seconds / 60, seconds % 60);
	}
	bool show_episode = view == VIEW_POD_EPISODES || view == VIEW_POD_LOCAL_SHOW;
	const char *progress = ep->finished ? tr(show_episode ? "audiobook_finished" : "podcast_filter_heard")
		: ep->in_progress ? tr(show_episode ? "abs_podcast_started" : "podcast_continue_listening") : "";
	const char *local = pod_has_download(ep) ? tr("abs_queue_done") : "";
	snprintf(subtitle, subtitle_size, "%s%s%s%s%s%s%s", local,
		local[0] && (date[0] || time[0] || progress[0]) ? "  " : "", date,
		date[0] && time[0] ? "  " : "", time, (date[0] || time[0]) && progress[0] ? "  " : "", progress);
}

static void pod_row_click(void *user, int index, lv_obj_t *row) {
	(void)user; (void)row;
	if (busy) return;
	if (view == VIEW_POD_SHOWS) {
		if (index < 0 || index >= pod_show_count) return;
		snprintf(pod_show_id, sizeof(pod_show_id), "%s", pod_shows[index].id);
		snprintf(pod_show_name, sizeof(pod_show_name), "%s", pod_shows[index].title);
		pod_show_scroll = lv_obj_get_scroll_y(content);
		pod_show_page = pod_page;
		view = VIEW_POD_EPISODES;
		request_podcast(JOB_POD_EPISODES, 0, NULL);
		return;
	}
	const abs_episode_row_t *episode = pod_row_at(index);
	if (!episode) return;
	snprintf(pod_detail_title, sizeof(pod_detail_title), "%s", episode->title);
	if (view == VIEW_POD_DOWNLOADS) {
		strcpy(pod_show_id, episode->show_id);
		snprintf(pod_show_name, sizeof(pod_show_name), "%s", episode->title[0] ? episode->title : tr("podcast_unknown_show"));
		pod_downloads_page = pod_page;
		view = VIEW_POD_LOCAL_SHOW;
		request_podcast(JOB_POD_LOCAL_SHOW, 0, NULL);
		return;
	}
	if (view == VIEW_POD_LATEST) {
		snprintf(pod_show_id, sizeof(pod_show_id), "%s", episode->show_id);
		pod_show_name[0] = '\0';
	}
	pod_detail_from = view;
	pod_episode_scroll = lv_obj_get_scroll_y(content);
	view = VIEW_POD_DETAIL;
	request_podcast(JOB_POD_DETAIL, pod_page, episode->episode_id);
}

static const char *pod_download_label(abs_download_state_t state) {
	switch (state) {
	case ABS_DL_QUEUED: return "abs_queue_queued";
	case ABS_DL_FETCHING: return "abs_queue_fetching";
	case ABS_DL_DOWNLOADING: return "abs_queue_downloading";
	case ABS_DL_FINALIZING: return "abs_queue_finalizing";
	case ABS_DL_PAUSING: return "abs_queue_stopping";
	case ABS_DL_PAUSED: return "abs_queue_paused";
	case ABS_DL_WAITING_NETWORK: return "abs_queue_waiting_network";
	default: return NULL;
	}
}

static void pod_art_reset(int i) {
	if (pod_art[i].widget) {
		lv_image_set_src(pod_art[i].widget, &icon_podcast_list);
		lv_obj_set_style_image_recolor_opa(pod_art[i].widget, LV_OPA_COVER, 0);
	}
	coverloader_release(COVERLOADER_ABS_EPISODE_BASE + i);
	cover_free(&pod_art[i].pixels);
	pod_art[i].requested = pod_art[i].pending = false;
	pod_art[i].show[0] = '\0';
}

static void pod_art_delete(lv_event_t *e) {
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	pod_art[i].widget = NULL;
	pod_art_reset(i);
}

static void pod_art_take(int i) {
	if (!pod_art[i].pending) return;
	bool finished = false;
	if (coverloader_take(COVERLOADER_ABS_EPISODE_BASE + i, &pod_art[i].pixels, &finished)) {
		lv_image_set_src(pod_art[i].widget, &pod_art[i].pixels.dsc);
		lv_obj_set_style_image_recolor_opa(pod_art[i].widget, LV_OPA_TRANSP, 0);
		finished = true;
	}
	if (finished) pod_art[i].pending = false;
}

static void pod_art_bind(const abs_episode_row_t *ep, int i, lv_obj_t *image) {
	if (!pod_art[i].widget) {
		pod_art[i].widget = image;
		lv_obj_add_event_cb(image, pod_art_delete, LV_EVENT_DELETE, (void *)(intptr_t)i);
		lv_image_set_src(image, &icon_podcast_list);
	}
	const char *show = ep ? ep->show_id : "";
	if (strcmp(pod_art[i].show, show)) {
		pod_art_reset(i);
		strcpy(pod_art[i].show, show);
	}
	if (!ep || pod_art[i].pixels.pixels) return;
	if (!pod_art[i].requested) {
		char path[ABS_COVER_PATH_MAX], audio[SONIX_LINKED_PATH_MAX];
		if ((view == VIEW_POD_LOCAL_SHOW && abs_episode_download_path(pod_list_server, pod_list_owner, show,
			ep->episode_id, NULL, audio, sizeof(audio)) && abs_episode_local_cover(audio, path, sizeof(path))) ||
			abs_cover_cached_shelf(pod_list_server, show, path, sizeof(path)) ||
			abs_cover_cached(pod_list_server, show, path, sizeof(path))) {
			coverloader_request_image(COVERLOADER_ABS_EPISODE_BASE + i, path, 64, 64);
			pod_art[i].requested = pod_art[i].pending = true;
		}
	}
	pod_art_take(i);
}

static void pod_remove_apply(void *user) {
	(void)user;
	if (view != VIEW_POD_DOWNLOADS || lv_screen_active() != audiobookshelf_screen || busy ||
		strcmp(pod_removal.server, pod_list_server) ||
		strcmp(pod_removal.owner, pod_list_owner)) return;
	device_state_t state;
	device_state_get(&state);
	char local[SONIX_LINKED_PATH_MAX];
	int removed = abs_episode_removal_apply(&pod_removal,
		abs_episode_playback_local_in_use(state.current_file, local, sizeof(local)) ? local : state.current_file);
	if (removed != pod_removal.count) gui_notify_popup("audiobookshelf_request_failed");
	free(pod_removal.episodes);
	pod_removal = (abs_episode_removal_t){0};
	request_podcast(JOB_POD_DOWNLOADS, 0, NULL);
}

static void pod_request_removal(const char *show, bool finished_only) {
	if (view != VIEW_POD_DOWNLOADS || busy) return;
	job_t job = {.kind = JOB_POD_REMOVE_PLAN, .pod_local_only = true, .finished_only = finished_only};
	free(pod_removal.episodes);
	pod_removal = (abs_episode_removal_t){0};
	if (show) strcpy(job.id, show);
	device_state_t state;
	device_state_get(&state);
	if (!abs_episode_playback_local_in_use(state.current_file, job.path, sizeof(job.path)))
		snprintf(job.path, sizeof(job.path), "%s", state.current_file);
	abs_profiles_active(job.profile_id, sizeof(job.profile_id));
	run_loading(&job);
}

static void pod_remove_plan(void *user) {
	pod_request_removal(pod_remove_show, (bool)(intptr_t)user);
}

static void pod_remove_played_cb(lv_event_t *e) {
	(void)e;
	pod_request_removal(NULL, true);
}

static void pod_show_menu(void *user, int index, lv_obj_t *button) {
	(void)user;
	const abs_episode_row_t *show = pod_row_at(index);
	if (busy || !show) return;
	strcpy(pod_remove_show, show->show_id);
	snprintf(pod_remove_title, sizeof(pod_remove_title), "%s", show->title[0] ? show->title : tr("podcast_unknown_show"));
	popover_item_t items[] = {
		{.label = "abs_podcast_remove_finished", .action = pod_remove_plan, .user = (void *)(intptr_t)1},
		{.label = "abs_podcast_remove_all", .action = pod_remove_plan},
	};
	popover_show(button, items, 2);
}

static void pod_row_decorate(void *user, int index, int slot, lv_obj_t *image, lv_obj_t *action) {
	(void)user;
	if (view == VIEW_POD_SHOWS) {
		abs_episode_row_t show = {0};
		bool valid = index >= 0 && index < pod_show_count;
		if (valid) strcpy(show.show_id, pod_shows[index].id);
		pod_art_bind(valid ? &show : NULL, slot, image);
		lv_obj_set_hidden(action, true);
		return;
	}
	const abs_episode_row_t *ep = pod_row_at(index);
	pod_art_bind(ep, slot, image);
	lv_obj_t *ring = lv_obj_get_child(action, 1);
	if (!ep) { download_progress_set(ring, DOWNLOAD_PROGRESS_HIDDEN); return; }
	if (view == VIEW_POD_DOWNLOADS) {
		lv_image_set_src(lv_obj_get_child(action, 0), &icon_ellipsis_vertical);
		lv_obj_set_hidden(action, false);
		lv_obj_set_clickable(action, true);
		return;
	}
	long long done, total;
	abs_download_state_t state = abs_download_episode_status(pod_list_server, pod_list_owner, ep->show_id, ep->episode_id, &done, &total);
	bool saved = pod_has_download(ep);
	const char *status = pod_download_label(state);
	int progress = saved ? DOWNLOAD_PROGRESS_HIDDEN : state == ABS_DL_DOWNLOADING ? download_progress_percent(done, total) :
		state == ABS_DL_FINALIZING ? 99 : state == ABS_DL_FETCHING ? DOWNLOAD_PROGRESS_UNKNOWN : DOWNLOAD_PROGRESS_HIDDEN;
	if (!ring && progress != DOWNLOAD_PROGRESS_HIDDEN) lv_obj_center(ring = download_progress_create(action, 28));
	download_progress_set(ring, progress);
	lv_obj_t *icon = lv_obj_get_child(action, 0);
	lv_obj_set_hidden(icon, progress != DOWNLOAD_PROGRESS_HIDDEN);
	if (progress == DOWNLOAD_PROGRESS_HIDDEN) lv_image_set_src(icon, saved ? &icon_check_small : status ? &icon_list_queue : &icon_download);
	lv_obj_set_hidden(action, !saved && !status && !wifi_connected());
	lv_obj_set_clickable(action, !saved && !status && pod_list_owner[0]);
}

static abs_download_state_t pod_current_download(long long *done, long long *total) {
	return abs_download_episode_status(pod_identity.server, pod_identity.owner,
		pod_identity.show, pod_identity.episode, done, total);
}

static void pod_update_download_progress(long long done, long long total) {
	if (!pod_download_status_label) return;
	char label[192];
	const char *downloading = tr("abs_queue_downloading");
	int percent = download_progress_percent(done, total);
	download_progress_set(pod_download_ring, percent);
	if (percent >= 0) snprintf(label, sizeof(label), "%s · %d%%", downloading, percent);
	else if (done >= 1024) snprintf(label, sizeof(label), "%s · %lld KiB", downloading, done / 1024);
	else snprintf(label, sizeof(label), "%s", downloading);
	if (strcmp(lv_label_get_text(pod_download_status_label), label))
		lv_label_set_text(pod_download_status_label, label);
}

static void pod_watch_download(void) {
	if (busy || pod_error || lv_screen_active() != audiobookshelf_screen || !power_screen_is_on() ||
		player_sheet_is_open()) return;
	if (view != VIEW_POD_DETAIL) {
		if (!pod_list) return;
		if (view == VIEW_POD_EPISODES || view == VIEW_POD_LATEST || view == VIEW_POD_LOCAL_SHOW) {
			unsigned revision = abs_download_revision();
			bool online = wifi_connected();
			if (revision != pod_list_download_revision || online != pod_list_wifi) {
				pod_list_download_revision = revision;
				pod_list_wifi = online;
				abs_list_refresh(pod_list);
			}
		}
		// Artwork can arrive between queue changes. Take it without rebinding
		// rows or reopening their on-card manifests.
		for (int i = 0; i < ABS_LIST_ROW_POOL; i++) pod_art_take(i);
		return;
	}
	if (!pod_detail) return;
	long long done, total;
	abs_download_state_t state = pod_current_download(&done, &total);
	if (state == pod_download_state) {
		if (state == ABS_DL_DOWNLOADING) pod_update_download_progress(done, total);
		return;
	}
	int scroll = lv_obj_get_scroll_y(content);
	draw_podcasts();
	lv_obj_scroll_to_y(content, scroll, LV_ANIM_OFF);
}

static const char *const pod_filter_labels[] = {"podcast_filter_all", "podcast_filter_unheard", "podcast_filter_heard"};

static void pod_pick_filter(void *user) {
	if (busy || view != VIEW_POD_LATEST) return;
	pod_latest_filter = (int)(intptr_t)user;
	request_podcast(JOB_POD_LATEST, 0, NULL);
	lv_obj_scroll_to_y(content, 0, LV_ANIM_OFF);
}

static void pod_filter_menu(lv_event_t *e) {
	popover_item_t items[2];
	for (int i = 1; i <= 2; i++) items[i - 1] = (popover_item_t){.label = pod_filter_labels[i],
		.action = pod_pick_filter, .user = (void *)(intptr_t)i, .checked = pod_latest_filter == i};
	popover_show(lv_event_get_current_target(e), items, 2);
}

static void pod_toggle_show_state(lv_event_t *e) {
	if (busy) return;
	unsigned state = (unsigned)(intptr_t)lv_event_get_user_data(e);
	if (view == VIEW_POD_LOCAL_SHOW) {
		pod_download_states ^= state;
		request_podcast(JOB_POD_LOCAL_SHOW, 0, NULL);
	} else if (view == VIEW_POD_EPISODES) {
		pod_show_states ^= state;
		pod_page = 0;
		draw_podcasts();
	} else return;
	lv_obj_scroll_to_y(content, 0, LV_ANIM_OFF);
}

static lv_obj_t *pod_control_strip(void) {
	lv_obj_t *strip = lv_obj_create(content);
	lv_obj_remove_style_all(strip);
	lv_obj_set_size(strip, lv_pct(100), LV_SIZE_CONTENT);
	lv_obj_set_style_pad_column(strip, 8, 0);
	lv_obj_set_style_pad_row(strip, 6, 0);
	lv_obj_set_flex_flow(strip, LV_FLEX_FLOW_ROW_WRAP);
	lv_obj_set_scrollable(strip, false);
	lv_obj_set_event_bubble(strip, true);
	return strip;
}

static void pod_show_state_filters(lv_obj_t *pills) {
	const char *labels[] = {"abs_podcast_unplayed", "abs_podcast_started", "audiobook_finished"};
	const unsigned states[] = {ABS_EP_UNPLAYED, ABS_EP_STARTED, ABS_EP_FINISHED};
	for (int i = 0; i < 3; i++) {
		unsigned selected_states = view == VIEW_POD_LOCAL_SHOW ? pod_download_states : pod_show_states;
		bool selected = (selected_states & states[i]) != 0;
		char label[96];
		snprintf(label, sizeof(label), "%s %s", selected ? "✓" : "–", tr(labels[i]));
		lv_obj_t *pill = settingsrow_pill_text(pills, label, states[i], pod_toggle_show_state);
		lv_obj_set_style_pad_hor(pill, 10, 0);
		lv_obj_set_height(pill, 46);
		lv_obj_set_style_text_font(lv_obj_get_child(pill, 0), &font_ui_18, 0);
		settingsrow_pill_active(pill, selected);
	}
}

static void pod_apply_sort(void) {
	if (view == VIEW_POD_SHOWS) request_podcast(JOB_POD_SHOWS, 0, NULL);
	else {
		abs_episode_sort(pod_episodes, pod_episode_count, pod_episode_sort);
		pod_page = 0;
		draw_podcasts();
	}
	lv_obj_scroll_to_y(content, 0, LV_ANIM_OFF);
}

static void pod_sort_pick(void *user) {
	if (busy || (view != VIEW_POD_SHOWS && view != VIEW_POD_EPISODES)) return;
	int pick = (int)(intptr_t)user;
	if (view == VIEW_POD_SHOWS) pod_show_by_date = pick == ABS_EPISODE_ADDED;
	else pod_episode_sort = (abs_episode_sort_t)pick;
	pod_apply_sort();
}

static void pod_sort_direction(void *user) {
	if (busy || (view != VIEW_POD_SHOWS && view != VIEW_POD_EPISODES)) return;
	if (view == VIEW_POD_SHOWS) pod_show_desc = user != NULL;
	else pod_episode_desc = user != NULL;
	pod_apply_sort();
}

static void pod_sort_menu(lv_event_t *e) {
	if (busy) return;
	bool shows = view == VIEW_POD_SHOWS;
	int field = shows ? (pod_show_by_date ? ABS_EPISODE_ADDED : ABS_EPISODE_TITLE) : pod_episode_sort;
	bool desc = shows ? pod_show_desc : pod_episode_desc;
	popover_item_t items[5];
	int n = 0;
	items[n++] = (popover_item_t){.label = "audiobookshelf_sort_title", .action = pod_sort_pick,
		.user = (void *)(intptr_t)ABS_EPISODE_TITLE, .checked = field == ABS_EPISODE_TITLE};
	if (!shows) items[n++] = (popover_item_t){.label = "podcast_sort_published", .action = pod_sort_pick,
		.user = (void *)(intptr_t)ABS_EPISODE_RELEASED, .checked = field == ABS_EPISODE_RELEASED};
	items[n++] = (popover_item_t){.label = "audiobookshelf_sort_added", .action = pod_sort_pick,
		.user = (void *)(intptr_t)ABS_EPISODE_ADDED, .checked = field == ABS_EPISODE_ADDED};
	items[n++] = (popover_item_t){.label = "audiobookshelf_sort_ascending", .action = pod_sort_direction, .checked = !desc};
	items[n++] = (popover_item_t){.label = "audiobookshelf_sort_descending", .action = pod_sort_direction,
		.user = (void *)1, .checked = desc};
	popover_show(lv_event_get_current_target(e), items, n);
}

static void draw_podcasts(void) {
	bool bulk = !pod_error && (view == VIEW_POD_EPISODES || view == VIEW_POD_LATEST);
	lv_obj_set_hidden(pod_bulk_button, !bulk);
	settingsrow_title_corner_slots(page_title, config, bulk ? 1 : 0);
	books_list = pod_list = NULL;
	pod_download_status_label = pod_download_ring = NULL;
	lv_obj_clean(content);
	lv_label_set_text(page_title, library_name[0] ? library_name : tr("podcasts"));
	if (view == VIEW_POD_HOME) {
		settingsrow_action(content, "audiobookshelf_podcast_shows", pod_open_cb, NULL);
		settingsrow_action(content, "audiobookshelf_podcast_latest", pod_open_cb, (void *)(intptr_t)1);
		return;
	}
	if (pod_error) {
		if (pod_error_text[0]) show_note_text(pod_error_text);
		else show_note("audiobookshelf_request_failed");
		settingsrow_action(content, "audiobookshelf_queue_retry", pod_retry_cb, NULL);
		return;
	}
	if (busy) {
		if (pod_retry.kind == JOB_POD_PLAY) {
			show_note("abs_queue_fetching");
			settingsrow_action(content, "audiobookshelf_queue_cancel", pod_cancel_play_cb, NULL);
		} else show_note("loading");
		return;
	}
	if (view == VIEW_POD_DETAIL) {
		if (pod_detail_from == VIEW_POD_LOCAL_SHOW) lv_label_set_text(page_title, pod_show_name);
		if (pod_detail) {
			if (pod_cover_path[0]) {
				cover_image_t *image = calloc(1, sizeof(*image));
				if (image && cover_load_image_file(pod_cover_path, 120, 120, COVER_FIT_CONTAIN, image)) {
					lv_obj_t *pic = lv_image_create(content);
					lv_image_set_src(pic, &image->dsc);
					lv_obj_add_event_cb(pic, home_cover_delete, LV_EVENT_DELETE, image);
				} else free(image);
			}
			show_note_text(pod_detail->title[0] ? pod_detail->title : pod_detail_title);
			if (pod_show_name[0] && pod_detail_from != VIEW_POD_LOCAL_SHOW) show_note_text(pod_show_name);
			if (pod_identity.owner[0]) settingsrow_action(content,
				pod_played ? "podcast_mark_unheard" : "podcast_mark_heard", pod_mark_cb, NULL);
			long long done, total;
			pod_download_state = pod_current_download(&done, &total);
			if (!pod_local_path[0] && pod_download_state == ABS_DL_DONE) {
				abs_episode_download_path(pod_identity.server, pod_identity.owner, pod_identity.show,
					pod_identity.episode, NULL, pod_local_path, sizeof(pod_local_path));
			}
			if (pod_local_path[0] && access(pod_local_path, R_OK) != 0) pod_local_path[0] = '\0';
			if (pod_local_path[0]) {
				settingsrow_action(content, "audiobookshelf_detail_play_local", pod_play_cb, NULL);
				settingsrow_action(content, "audiobookshelf_remove_episode_download", pod_remove_cb, NULL);
				show_note("abs_queue_done");
			} else if (pod_detail_from == VIEW_POD_LOCAL_SHOW) {
				show_note("tidal_download_missing"); // shared on-card missing-download text
			} else {
				bool online = wifi_connected();
				if (online) settingsrow_action(content, "medialist_play", pod_play_cb, NULL);
				else show_note("podcast_offline_no_wifi");
				const char *status = pod_download_label(pod_download_state);
				if (status) {
					lv_obj_t *row = settingsrow_action(content, status, open_podcast_queue_cb, NULL);
					if (pod_download_state == ABS_DL_DOWNLOADING || pod_download_state == ABS_DL_FETCHING || pod_download_state == ABS_DL_FINALIZING) {
						pod_download_status_label = settingsrow_name_label(row);
						lv_obj_set_width(pod_download_status_label, lv_pct(85));
						pod_download_ring = download_progress_create(row, 32);
						lv_obj_align(pod_download_ring, LV_ALIGN_RIGHT_MID, 0, 0);
						if (pod_download_state == ABS_DL_DOWNLOADING) pod_update_download_progress(done, total);
						else download_progress_set(pod_download_ring, pod_download_state == ABS_DL_FINALIZING ? 99 : DOWNLOAD_PROGRESS_UNKNOWN);
					}
				} else if (online) settingsrow_action(content, "podcast_download", pod_enqueue_cb, NULL);
			}
			if (pod_detail->description[0]) show_note_text(pod_detail->description);
			if (pod_detail->chapter_count) {
				settingsrow_heading(content, "chapters");
				for (int i = 0; i < pod_detail->chapter_count; i++) {
					double start = pod_detail->chapters[i].start;
					if (start > 86400. * 30) continue;
					char line[160];
					long sec = (long)start;
					snprintf(line, sizeof(line), "%ld:%02ld  %s", sec / 60, sec % 60, pod_detail->chapters[i].title);
					show_note_text(line);
				}
			}
		}
		return;
	}
	if (view == VIEW_POD_DOWNLOADS) {
		lv_label_set_text(page_title, tr("abs_podcast_downloads"));
		settingsrow_action(content, "abs_podcast_transfer_queue", open_podcast_queue_cb, NULL);
	}
	if (view == VIEW_POD_SHOWS) {
		settingsrow_action(content, "search", open_search_cb, NULL);
		if (!pod_search[0]) settingsrow_action(content, "audiobookshelf_sort", pod_sort_menu, NULL);
	}
	if (view == VIEW_POD_EPISODES || view == VIEW_POD_LOCAL_SHOW) lv_label_set_text(page_title, pod_show_name);
	bool more = pod_more;
	if (view == VIEW_POD_LATEST) settingsrow_action(content, pod_filter_labels[pod_latest_filter], pod_filter_menu, NULL);
	if (view == VIEW_POD_EPISODES) {
		settingsrow_heading(content, "podcast_play_next");
		lv_obj_t *play = pod_control_strip();
		const char *labels[] = {"abs_podcast_oldest", "abs_podcast_newest"};
		for (int i = 0; i < 2; i++) {
			lv_obj_t *button = settingsrow_pill(play, labels[i], i == 0, pod_play_next_cb);
			lv_obj_set_width(button, 0);
			lv_obj_set_flex_grow(button, 1);
			lv_obj_set_style_pad_hor(button, 8, 0);
			settingsrow_pill_active(button, true);
		}
		lv_obj_t *sort = pod_control_strip();
		pod_show_state_filters(sort);
		lv_obj_t *sort_button = settingsrow_pill(sort, "audiobookshelf_sort", 0, pod_sort_menu);
		lv_obj_set_height(sort_button, 46);
		lv_obj_set_style_pad_hor(sort_button, 16, 0);
		lv_obj_set_style_text_font(lv_obj_get_child(sort_button, 0), &font_ui_18, 0);
		settingsrow_pill_active(sort_button, false);
	}
	if (view == VIEW_POD_LOCAL_SHOW) pod_show_state_filters(pod_control_strip());
	int total = view == VIEW_POD_SHOWS ? pod_show_count : pod_project_rows();
	int count = view == VIEW_POD_SHOWS ? total : pod_visible;
	if (view == VIEW_POD_EPISODES) more = (pod_page + 1) * ABS_PAGE_LIMIT < total;
	if (view == VIEW_POD_SHOWS && pod_search[0]) {
		show_note_text(pod_search);
		if (more) show_note("audiobookshelf_podcast_search_overflow");
		more = false;
	}
	if (count <= 0) show_note("audiobookshelf_podcast_empty");
	else {
		bool episodes = view != VIEW_POD_SHOWS;
		abs_list_config_t rows = {.parent = content, .row_height = 112, .row_gap = 6,
			.bind = pod_row_bind, .click = pod_row_click,
			.decorate = pod_row_decorate,
			.action = view == VIEW_POD_DOWNLOADS ? pod_show_menu : episodes ? pod_row_download : NULL};
		pod_list = abs_list_create(&rows);
		if (pod_list) {
			pod_list_download_revision = abs_download_revision();
			pod_list_wifi = wifi_connected();
			abs_list_set_count(pod_list, count);
		}
	}
	if (pod_page > 0) settingsrow_action(content, "audiobookshelf_previous_page", pod_page_cb, (void *)(intptr_t)(pod_page - 1));
	if (more) settingsrow_action(content, "audiobookshelf_next_page", pod_page_cb, (void *)(intptr_t)(pod_page + 1));
	if (view == VIEW_POD_DOWNLOADS && (count > 0 || pod_page > 0))
		settingsrow_action(content, "abs_podcast_remove_finished", pod_remove_played_cb, NULL);
}

static bool back_guard(void) {
	if (view >= VIEW_POD_HOME) {
		pthread_mutex_lock(&job_lock);
		browse_generation++;
		http_op_cancel(&pod_show_op);
		pthread_mutex_unlock(&job_lock);
		pod_error = false;
		if (busy && pod_retry.kind == JOB_POD_PLAY) abs_episode_stream_cancel();
		busy = false;
		toast_busy_end();
		if (view == VIEW_POD_HOME || view == VIEW_POD_DOWNLOADS) { clear_podcasts(); draw_libraries(); return true; }
		if (view == VIEW_POD_DETAIL) {
			free(pod_detail); pod_detail = NULL;
			view = pod_detail_from;
			if (view == VIEW_POD_LOCAL_SHOW) request_podcast(JOB_POD_LOCAL_SHOW, pod_page, NULL);
			else {
				draw_podcasts();
				lv_obj_scroll_to_y(content, pod_episode_scroll, LV_ANIM_OFF);
			}
		} else if (view == VIEW_POD_LOCAL_SHOW) {
			view = VIEW_POD_DOWNLOADS;
			request_podcast(JOB_POD_DOWNLOADS, pod_downloads_page, NULL);
		} else if (view == VIEW_POD_EPISODES) {
			view = VIEW_POD_SHOWS;
			pod_page = pod_show_page;
			draw_podcasts();
			lv_obj_scroll_to_y(content, pod_show_scroll, LV_ANIM_OFF);
		} else {
			view = VIEW_POD_HOME;
			draw_podcasts();
		}
		return true;
	}
	// §8.1 line 468: back/navigation is always allowed — there is no download
	// back guard. The §8.1 busy-bit guards taps (an in-flight browse must not
	// build a second session on top of a half-drawn page), never navigation.
	if (view == VIEW_GROUPS) { draw_filters(); return true; }
	if (view == VIEW_FILTERS) {
		if (browse_query.filter != ABS_FILTER_NONE) all_books_cb(NULL);
		else draw_books();
		return true;
	}
	if (view == VIEW_ITEMS && search_query[0]) {
		draw_home();
		return true;
	}
	if (view == VIEW_ITEMS && browse_query.filter == ABS_FILTER_PROGRESS) {
		// This filter has no group list of its own. Return to All books so
		// the next Back can leave the library instead of reopening filters.
		all_books_cb(NULL);
		return true;
	}
	if (view == VIEW_ITEMS && browse_query.filter != ABS_FILTER_NONE) {
		// Back from a filtered list reopens that filter's group list. When
		// another kind's projection is still held, refetch instead of showing
		// the wrong values under the filter's title.
		if (groups && group_kind == browse_query.filter) {
			group_page = 0;
			draw_groups();
		} else {
			request_group_kind(browse_query.filter);
		}
		return true;
	}
	if (view == VIEW_ITEMS) { draw_home(); return true; }
	if (view == VIEW_HOME && busy) {
		pthread_mutex_lock(&job_lock);
		browse_generation++;
		busy = false;
		pthread_mutex_unlock(&job_lock);
		toast_busy_end();
	}
	if (view != VIEW_HOME) return false;
	draw_libraries();
	return true;
}

static void job_done_async(void *user) {
	job_result_t done = *(job_result_t *)user;
	free(user);
	pthread_mutex_lock(&job_lock);
	bool stale = done.generation != browse_generation;
	if (!stale) busy = have_pending && !pending.background;
	pthread_mutex_unlock(&job_lock);
	if (!stale && !busy) toast_busy_end();

	// A stale result cannot repaint another profile or view.
	if (stale && done.kind != JOB_LINK) {
		audiobookshelf_detail_free(done.payload);
		free(done.home);
		free(done.pod_shows);
		free(done.pod_episodes);
		free(done.pod_detail);
		free(done.removal.episodes);
		free(done.found_libraries);
		return;
	}
	if (done.background && !done.ok) { free(done.pod_shows); free(done.pod_episodes); return; }
	if (done.found_libraries) {
		memcpy(libraries, done.found_libraries, (size_t)done.found_count * sizeof(*libraries));
		library_count = done.found_count;
		free(done.found_libraries);
	}
	if (done.kind >= JOB_POD_SHOWS) {
		if (done.kind == JOB_POD_BULK_DOWNLOAD) {
			if (done.pod_count > 0) downloads_badge_dirty = true;
			if (lv_screen_active() == audiobookshelf_screen) {
				char message[192];
				if (done.ok && !done.pod_count) gui_notify_popup("abs_podcast_bulk_none");
				else {
					snprintf(message, sizeof(message), tr(done.ok ? "abs_podcast_bulk_queued" :
						"abs_podcast_bulk_incomplete"), done.pod_count);
					gui_notify_popup(message);
				}
				if (pod_list) abs_list_refresh(pod_list);
			}
			return;
		}
		if (done.kind == JOB_POD_REMOVE_PLAN) {
			free(pod_removal.episodes);
			pod_removal = done.removal;
			if (!done.ok) gui_notify_popup("audiobookshelf_request_failed");
			else if (!pod_removal.count) gui_notify_popup("abs_podcast_nothing_to_remove");
			else {
				char message[ABS_NAME_MAX + 96];
				if (pod_removal.show[0])
					snprintf(message, sizeof(message), tr("abs_podcast_remove_confirm"), pod_removal.count, pod_remove_title);
				else
					snprintf(message, sizeof(message), tr("abs_podcast_remove_played_confirm"), pod_removal.count);
				confirm_show(pod_removal.finished_only ? "abs_podcast_remove_finished" : "abs_podcast_remove_all",
					message, "remove", pod_remove_apply, NULL);
			}
			return;
		}
		if (done.kind == JOB_POD_ENQUEUE && view != VIEW_POD_DETAIL) {
			if (done.ok) downloads_badge_dirty = true;
			else gui_notify_popup("audiobookshelf_request_failed");
			abs_list_refresh(pod_list);
			return;
		}
		pod_error = !done.ok;
		snprintf(pod_error_text, sizeof(pod_error_text), "%s", done.error);
		if (done.ok) {
			if (done.kind == JOB_POD_SHOWS) {
				free(pod_shows); pod_shows = done.pod_shows;
				pod_show_count = done.pod_count;
				snprintf(pod_list_server, sizeof(pod_list_server), "%s", done.pod_list_server);
				snprintf(pod_list_owner, sizeof(pod_list_owner), "%s", done.pod_list_owner);
			} else if (done.kind == JOB_POD_DETAIL) {
				free(pod_detail); pod_detail = done.pod_detail;
				snprintf(pod_local_path, sizeof(pod_local_path), "%s", done.pod_local_path);
				pod_identity = done.pod_identity;
				pod_played = done.pod_played;
				snprintf(pod_cover_path, sizeof(pod_cover_path), "%.511s", done.cover_path);
			} else if (done.kind == JOB_POD_ENQUEUE) {
				downloads_badge_dirty = true;
			} else if (done.kind == JOB_POD_REMOVE) {
				pod_local_path[0] = '\0';
				if (pod_detail_from == VIEW_POD_LOCAL_SHOW && lv_screen_active() == audiobookshelf_screen) {
					free(pod_detail); pod_detail = NULL;
					view = VIEW_POD_LOCAL_SHOW;
					request_podcast(JOB_POD_LOCAL_SHOW, 0, NULL);
					return;
				}
			} else if (done.kind == JOB_POD_PLAY) {
				if (lv_screen_active() == audiobookshelf_screen &&
					(access(done.pod_local_path, R_OK) == 0 || abs_episode_stream_owns(done.pod_local_path))) {
					abs_episode_playback_register(done.pod_local_path, &done.pod_identity);
					const char *paths[] = {done.pod_local_path};
					device_state_play_list_ordered_at(paths, 1, 0, -1.0);
					player_refresh_now_playing();
					draw_podcasts();
					switch_screen(player_screen);

				}
				return;
			} else {
				free(pod_episodes); pod_episodes = done.pod_episodes;
				pod_episode_count = done.pod_count;
				if (done.kind == JOB_POD_EPISODES) abs_episode_sort(pod_episodes, pod_episode_count, pod_episode_sort);
				snprintf(pod_list_server, sizeof(pod_list_server), "%s", done.pod_list_server);
				snprintf(pod_list_owner, sizeof(pod_list_owner), "%s", done.pod_list_owner);
			}
			if (done.kind < JOB_POD_DETAIL) {
				pod_more = done.pod_more;
				if (!done.background || done.kind != JOB_POD_EPISODES) pod_page = done.pod_page;
			}
		} else {
			free(done.pod_shows); free(done.pod_episodes); free(done.pod_detail);
		}
		if (lv_screen_active() == audiobookshelf_screen && view >= VIEW_POD_HOME) {
			int scroll = lv_obj_get_scroll_y(content);
			draw_podcasts();
			if (done.background) lv_obj_scroll_to_y(content, scroll, LV_ANIM_OFF);
		}
		return;
	}

	if (!done.ok) {
		if (done.kind == JOB_LIBRARIES && lv_screen_active() == audiobookshelf_screen) {
			draw_libraries();
			if (done.error[0]) show_note_text(done.error);
			return;
		}
		if (done.kind == JOB_DETAIL) {
			// §9.2: a network/metadata failure paints the detail screen's
			// own error state -- Back stays available, no modal over it.
			audiobookshelfdetail_receive_t fail = {
				.detail = NULL,
				.error = done.error[0] ? done.error : tr("audiobookshelf_detail_failed"),
			};
			audiobookshelfdetail_receive(&fail);
			return;
		}
		gui_notify_popup(done.error[0] ? done.error : tr("audiobookshelf_request_failed"));
		return;
	}

	switch (done.kind) {
	case JOB_TEST:
		// A validation that succeeded while the editor was up steps back to
		// the picker; a failure already popped over it, where the value can be
		// corrected and re-saved.
		if (lv_screen_active() == audiobookshelfprofiles_editor_screen()) back_btn_cb(NULL);
		toast_success("audiobookshelf_connected");
		draw_libraries();
		break;
	case JOB_LIBRARIES:
		if (view == VIEW_LIBRARIES) draw_libraries();
		break;
	case JOB_HOME:
		free(home);
		home = done.home;
		if (view == VIEW_HOME) draw_home();
		break;
	case JOB_BROWSE:
	case JOB_SEARCH:
		draw_books();
		break;
	case JOB_GROUPS:
		draw_groups();
		break;
	case JOB_LINK:
		toast_success("audiobookshelf_linked");
		break;
	case JOB_DETAIL: {
		// §9.3: the model's ownership moves here, once, on the GUI thread.
		// The detail module keeps it only while its screen stays loaded; the
		// page records the worker's local-match outcome for its actions
		// (Play/Link/Queue) when it was accepted. The cover path rides along
		// (§9.1 wave 2): empty means text-only.
		audiobookshelfdetail_receive_t deliver = {
			.detail = done.payload,
			.local = done.local,
			.local_path = done.local_path,
			.cover_path = done.cover_path,
		};
		if (audiobookshelfdetail_receive(&deliver)) {
			snprintf(selected_local_book, sizeof(selected_local_book), "%s", done.local_path);
		}
		break;
	}
	default:
		break;
	}
}

// Publishes a completed browse/search page under job_lock. §10.2 ownership:
// the GUI takes the heap page only when the job's generation still matches;
// a cancelled or superseded page is freed right here on the worker path. The
// previous published page is never touched from this side -- submit() already
// released it before this job began.
static void publish_page(audiobookshelf_item_t *buffer, int count, int total, bool overflow,
						 uint32_t generation, const char *search_text) {
	pthread_mutex_lock(&job_lock);
	if (generation != browse_generation) {
		pthread_mutex_unlock(&job_lock);
		free(buffer);
		return;
	}
	page_items = buffer;
	page_count = count;
	page_total = total;
	search_overflow = overflow;
	snprintf(search_query, sizeof(search_query), "%s", search_text ? search_text : "");
	pthread_mutex_unlock(&job_lock);
}

static void pod_covers_ready(void *user) {
	pthread_mutex_lock(&job_lock);
	bool current = (uint32_t)(uintptr_t)user == browse_generation;
	pthread_mutex_unlock(&job_lock);
	if (current && !busy && pod_list && lv_screen_active() == audiobookshelf_screen) abs_list_refresh(pod_list);
}

static void *worker_main(void *user) {
	(void)user;
	thread_be_background("audiobookshelf");
	for (;;) {
		pthread_mutex_lock(&job_lock);
		while (!have_pending) pthread_cond_wait(&job_cond, &job_lock);
		job_t job = pending;
		have_pending = false;
		pthread_mutex_unlock(&job_lock);

		// Network calls run unlocked; the result is published under job_lock.
		job_result_t done = {.kind = job.kind, .background = job.background, .generation = job.generation};
		abs_nav_key_t key = pod_key(&job);
		char dl_resume_file[1280] = "";
		double dl_seconds = 0;
		bool dl_finished = false;
		long long dl_updated_ms = 0;
		char dl_server[512] = "";
		abs_auth_snapshot_t keep_auth = {0};
		char cover_ids[ABS_COVER_FILES_MAX][ABS_ID_MAX];
		int cover_count = 0;

		if (job.kind == JOB_TEST || job.kind == JOB_LIBRARIES) {
			done.found_libraries = wifi_connected() ? calloc(ABS_LIBRARY_MAX, sizeof(*libraries)) : NULL;
			if (done.found_libraries) {
				done.found_count = audiobookshelf_libraries(done.found_libraries, ABS_LIBRARY_MAX);
				done.ok = done.found_count >= 0;
				if (!done.ok) { free(done.found_libraries); done.found_libraries = NULL; }
			}
		} else if (job.kind >= JOB_POD_SHOWS) {
			abs_auth_snapshot_t auth;
			if (audiobookshelf_browse_credentials(&auth)) {
				pthread_mutex_lock(&job_lock);
				bool current = job.generation == browse_generation && !strcmp(auth.profile_id, job.profile_id);
				if (current) http_op_clear(&pod_show_op);
				pthread_mutex_unlock(&job_lock);
				int count = -1;
				// Browsing retained media uses the card's profile/owner binding.
				// Connectivity does not turn a local Downloads job into a remote one.
				bool online = (!job.pod_local_only || job.kind == JOB_POD_PLAY) && wifi_connected();
				char owner[ABS_ID_MAX] = "";
				bool verified_owner = false;
				if (current) {
					if (job.pod_local_only && job.kind == JOB_POD_PLAY) {
						// The binding was verified for this exact server, profile and token.
						verified_owner = abs_episode_owner_cached(&auth, owner) && online;
					} else if (online && audiobookshelf_episode_owner(&auth, &pod_show_op, owner)) {
						verified_owner = true;
						abs_episode_owner_remember(&auth, owner);
					}
					else if (job.kind != JOB_POD_ENQUEUE) abs_episode_owner_cached(&auth, owner);
				}
				if (current && online && job.kind == JOB_POD_SHOWS) {
					int cap = job.text[0] ? ABS_SEARCH_DISPLAY_LIMIT : ABS_PAGE_LIMIT;
					done.pod_shows = calloc((size_t)cap, sizeof(*done.pod_shows));
					if (done.pod_shows) count = audiobookshelf_podcast_shows(&auth, job.id,
						job.text, job.page, job.podcast_order, done.pod_shows, cap, &done.pod_more, &pod_show_op);
					if (count > 0 && verified_owner) {
						audiobookshelf_podcast_unheard(&auth, owner, done.pod_shows, count, &pod_show_op);
						strcpy(done.pod_list_server, auth.server);
						strcpy(done.pod_list_owner, owner);
						for (int i = 0; i < count && i < ABS_COVER_FILES_MAX; i++) strcpy(cover_ids[cover_count++], done.pod_shows[i].id);
					}
				} else if (current && online && job.kind == JOB_POD_LATEST) {
					done.pod_episodes = calloc(ABS_PAGE_LIMIT, sizeof(*done.pod_episodes));
					if (done.pod_episodes) count = job.podcast_filter == 2
						? audiobookshelf_recent_heard(&auth, owner, job.id, job.page, done.pod_episodes,
							ABS_PAGE_LIMIT, &done.pod_more, &pod_show_op)
						: audiobookshelf_latest_episodes(&auth, job.id,
							job.page, done.pod_episodes, ABS_PAGE_LIMIT, &done.pod_more, &pod_show_op);
				} else if (current && online && job.kind == JOB_POD_EPISODES) {
					count = audiobookshelf_show_episodes(&auth, job.id, &pod_show_op, &done.pod_episodes, NULL);
				} else if (current && (job.kind == JOB_POD_DOWNLOADS || job.kind == JOB_POD_LOCAL_SHOW)) {
					done.pod_episodes = calloc(ABS_PAGE_LIMIT, sizeof(*done.pod_episodes));
					if (done.pod_episodes) count = !owner[0] ? 0 : abs_episode_download_list(auth.server, owner,
						job.kind == JOB_POD_LOCAL_SHOW ? job.id : NULL, job.podcast_download_states, job.page * ABS_PAGE_LIMIT,
						done.pod_episodes, ABS_PAGE_LIMIT, &done.pod_more);
				} else if (current && owner[0] && job.kind == JOB_POD_REMOVE_PLAN) {
					strcpy(done.removal.server, auth.server);
					strcpy(done.removal.owner, owner);
					strcpy(done.removal.show, job.id);
					done.removal.finished_only = job.finished_only;
					if (abs_episode_removal_plan(&done.removal, job.path)) count = 1;
				} else if (current && job.kind == JOB_POD_DETAIL) {
					done.pod_detail = calloc(1, sizeof(*done.pod_detail));
					abs_episode_manifest_t local;
					bool on_card = done.pod_detail && abs_episode_download_path(auth.server, owner,
						job.id, job.episode_id, &local, done.pod_local_path, sizeof(done.pod_local_path));
					if (done.pod_detail && online && audiobookshelf_episode(&auth, job.id, job.episode_id, done.pod_detail, &pod_show_op)) count = 1;
					else if (on_card) {
						strcpy(done.pod_detail->show_id, local.show);
						strcpy(done.pod_detail->episode_id, local.episode);
						strcpy(done.pod_detail->title, local.title);
						done.pod_detail->track.duration = local.duration;
						count = 1;
					}
					if (count == 1) {
						abs_episode_manifest_t *id = &done.pod_identity;
						if (on_card) *id = local;
						else {
							strcpy(id->server, auth.server); strcpy(id->owner, owner);
							strcpy(id->show, done.pod_detail->show_id); strcpy(id->episode, done.pod_detail->episode_id);
							strcpy(id->title, done.pod_detail->title);
							id->duration = done.pod_detail->track.duration;
						}
						if (verified_owner) audiobookshelf_episode_reconcile(&auth, id, &pod_show_op);
						if (!(on_card && abs_episode_local_cover(done.pod_local_path, done.cover_path, sizeof(done.cover_path))) &&
							!abs_cover_cached(auth.server, job.id, done.cover_path, sizeof(done.cover_path)) &&
							verified_owner && !http_op_cancelled(&pod_show_op))
							abs_cover_fetch(&auth, job.id, NULL, done.cover_path, sizeof(done.cover_path), NULL, 0);
						abs_episode_checkpoint_t checkpoint;
						if (owner[0] && audiobookdb_episode_get(id, &checkpoint, NULL)) done.pod_played = checkpoint.finished;
						char plain[sizeof(done.pod_detail->description)];
						description_from_html(done.pod_detail->description, strlen(done.pod_detail->description), plain, sizeof(plain));
						strcpy(done.pod_detail->description, plain);
					}
				} else if (current && verified_owner && job.kind == JOB_POD_BULK_DOWNLOAD) {
					done.ok = abs_episode_queue_unfinished(&auth, owner, job.library_id, job.id, &pod_show_op, &done.pod_count);
				} else if (current && online && owner[0] && job.kind == JOB_POD_ENQUEUE) {
					abs_download_enqueue_t req = {.profile_id = auth.profile_id, .server = auth.server, .owner_id = owner,
						.library_id = job.library_id, .destination = "", .item_id = job.id, .episode_id = job.episode_id,
						.title = job.title[0] ? job.title : job.episode_id, .remote_progress = -1};
					if (abs_download_enqueue_episode(&req, NULL, NULL, done.error, sizeof(done.error))) count = 1;
				} else if (current && owner[0] && job.kind == JOB_POD_REMOVE) {
					if (abs_episode_download_remove(auth.server, owner, job.id, job.episode_id, job.path)) count = 1;
				} else if (current && owner[0] && job.kind == JOB_POD_PLAY) {
					abs_episode_manifest_t *id = &done.pod_identity;
					if (abs_episode_download_path(auth.server, owner, job.id, job.episode_id,
						id, done.pod_local_path, sizeof(done.pod_local_path))) {
						if (verified_owner) {
							audiobookshelf_episode_refresh_position(&auth, id, &pod_show_op);
						}
						count = 1;
					} else if (verified_owner && !job.pod_local_only) {
						abs_episode_t *episode = calloc(1, sizeof(*episode));
						bool resolved = episode && audiobookshelf_episode(&auth, job.id, job.episode_id, episode, &pod_show_op);
						if (resolved && !abs_episode_extension(&episode->track)) {
							snprintf(done.error, sizeof(done.error), "This episode uses an unsupported audio format.");
						} else if (resolved && !http_op_cancelled(&pod_show_op)) {
							strcpy(id->server, auth.server); strcpy(id->owner, owner);
							strcpy(id->show, episode->show_id); strcpy(id->episode, episode->episode_id);
							strcpy(id->title, episode->title); strcpy(id->file, episode->file_id);
							abs_episode_filename(episode, id->audio, sizeof(id->audio));
							id->bytes = episode->track.size;
							id->duration = episode->track.duration;
							audiobookshelf_episode_refresh_position(&auth, id, &pod_show_op);
							abs_episode_checkpoint_t checkpoint;
							double resume = audiobookdb_episode_get(id, &checkpoint, NULL) && !checkpoint.finished
								? checkpoint.seconds : 0;
							pthread_mutex_lock(&job_lock);
							current = job.generation == browse_generation;
							pthread_mutex_unlock(&job_lock);
							if (current && abs_episode_stream_start(&auth, episode, resume, job.path, &pod_show_op,
								done.pod_local_path, sizeof(done.pod_local_path))) count = 1;
						}
						free(episode);
					}
					if (count > 0 && job.pod_keep_playing && verified_owner) {
						// Only the verified binding is needed when enqueueing.
						strcpy(keep_auth.profile_id, auth.profile_id);
						strcpy(keep_auth.server, auth.server);
					}
				}
				if (count > 0 && done.pod_episodes && owner[0]) {
					if (job.kind != JOB_POD_DOWNLOADS)
						audiobookshelf_episode_badges(&auth, owner, done.pod_episodes, count, &pod_show_op, verified_owner);
					snprintf(done.pod_list_server, sizeof(done.pod_list_server), "%s", auth.server);
					snprintf(done.pod_list_owner, sizeof(done.pod_list_owner), "%s", owner);
					if (verified_owner && (job.kind == JOB_POD_EPISODES || job.kind == JOB_POD_LATEST)) {
						for (int i = 0; i < count && cover_count < ABS_COVER_FILES_MAX; i++) {
							const char *show = done.pod_episodes[i].show_id;
							int j = 0;
							while (j < cover_count && strcmp(cover_ids[j], show)) j++;
							if (show[0] && j == cover_count) strcpy(cover_ids[cover_count++], show);
						}
					}
				}
				if (count >= 0 && verified_owner && pod_cache_row_size(job.kind)) {
					keep_auth = auth;
					strcpy(done.pod_list_owner, owner);
					strcpy(done.pod_list_server, auth.server);
				}
				if (job.kind != JOB_POD_BULK_DOWNLOAD) done.ok = count >= 0;
				if (job.kind != JOB_POD_BULK_DOWNLOAD) done.pod_count = count;
				done.pod_page = job.page;
				abs_profiles_snapshot_wipe(&auth);
			}
		} else if (job.kind == JOB_HOME) {
			done.home = calloc(1, sizeof(*done.home));
			abs_auth_snapshot_t auth;
			if (done.home && audiobookshelf_browse_credentials(&auth)) {
				if ((!job.profile_id[0] || !strcmp(auth.profile_id, job.profile_id)) &&
					audiobookshelf_home(&auth, job.id, done.home->items, done.home->counts)) {
					for (int row = 0; row < 2; row++) for (int i = 0; i < done.home->counts[row]; i++) {
						pthread_mutex_lock(&job_lock);
						bool current = browse_generation == job.generation;
						pthread_mutex_unlock(&job_lock);
						if (current && done.home->items[row][i].cover[0])
							abs_cover_fetch_shelf(&auth, done.home->items[row][i].id, done.home->covers[row][i],
								sizeof(done.home->covers[row][i]));
					}
				}
				abs_profiles_snapshot_wipe(&auth);
			}
			done.ok = true;
		} else if (job.kind == JOB_BROWSE) {
			// §10.2: a 40-item server page in one heap allocation owned by
			// this job. On a stale generation it never reaches the screen.
			audiobookshelf_item_t *buffer = calloc(ABS_BROWSE_PAGE_LIMIT, sizeof(*buffer));
			if (!buffer) snprintf(done.error, sizeof(done.error), "%s", tr("out_of_memory"));
			else {
				int total = 0;
				int count = audiobookshelf_browse(&job.query, buffer, ABS_BROWSE_PAGE_LIMIT, &total);
				if (count >= 0) {
					publish_page(buffer, count, total, false, job.generation, "");
					done.ok = true;
				} else free(buffer);
			}
		} else if (job.kind == JOB_SEARCH) {
			// §10.1/§10.2: the search contract is one request carrying the
			// 101-entry probe; at most the 100 kept matches are stored, and a
			// usable 101st becomes the honest "more than 100 matches" evidence.
			audiobookshelf_item_t *buffer = calloc(ABS_SEARCH_DISPLAY_LIMIT, sizeof(*buffer));
			if (!buffer) snprintf(done.error, sizeof(done.error), "%s", tr("out_of_memory"));
			else {
				bool more = false;
				int count = audiobookshelf_search_ex(job.id, job.text, buffer,
													 ABS_SEARCH_DISPLAY_LIMIT, &more);
				if (count >= 0) {
					publish_page(buffer, count, count, more, job.generation, job.text);
					done.ok = true;
				} else free(buffer);
			}
		} else if (job.kind == JOB_GROUPS) {
			audiobookshelf_library_t *next = NULL;
			bool truncated = false;
			int oversized = 0;
			int count = audiobookshelf_groups_ex(job.id, job.group, &next, &truncated, &oversized);
			if (count >= 0) {
				pthread_mutex_lock(&job_lock);
				if (job.generation != browse_generation) {
					pthread_mutex_unlock(&job_lock);
					free(next); // §10.2: the stale projection is never adopted
				} else {
					free(groups);
					groups = next;
					group_count = count;
					group_page = 0;
					group_kind = job.group;
					group_truncated = truncated;
					group_oversized = oversized;
					pthread_mutex_unlock(&job_lock);
					done.ok = true;
				}
			}
		} else if (job.kind == JOB_DETAIL) {
			// §9.2: metadata fetch first, then the whole-catalog local scan,
			// both here on the worker (the scan used to run synchronously in
			// item_click_cb on the LVGL thread). The model is worker-owned
			// until the GUI thread's generation check consumes it.
			audiobookshelf_detail_t *detail = NULL;
			// The §9.2 identity copy carries the profile the tap happened
			// under; if the active profile changed before this job ran, the
			// request would resolve a different server for the same item id
			// -- refuse instead of showing another server's copy. (A profile
			// switch also bumps the generation, so normally this guard is a
			// second net, not the only one. The §11.1 migration window's
			// empty profile id skips it.)
			char tap_profile[ABS_PROFILE_ID_MAX] = "";
			abs_profiles_active(tap_profile, sizeof(tap_profile));
			if (job.profile_id[0] && strcmp(tap_profile, job.profile_id) != 0) {
				snprintf(done.error, sizeof(done.error), "%s",
						 "The Audiobookshelf session changed before the details loaded.");
			} else {
				detail = audiobookshelf_detail(job.id);
			}
			if (detail) {
				// The §11.5 local states, on the FRESH expanded item (its
				// title/author/tracks are the server's current ones): a
				// same-server linked copy plays, an other-server one never
				// links or plays, everything else links or downloads.
				char local[1280] = "";
				if (abs_unique_local_match(&detail->item, local, sizeof(local))) {
					if (audiobookshelf_local_linked(local, detail->item.id)) {
						done.local = ABS_DETAIL_LOCAL_PLAY;
					} else if (audiobookshelf_local_owned_elsewhere(local)) {
						done.local = ABS_DETAIL_LOCAL_OTHER_SERVER;
					} else {
						done.local = ABS_DETAIL_LOCAL_LINK;
					}
					snprintf(done.local_path, sizeof(done.local_path), "%s", local);
				}
				// §9.1/§9.3 wave 2: the authenticated cover, fetched by this
				// same job under the browsing identity's pinned snapshot so
				// its origin is exactly the one the expanded model came
				// from. Best-effort by §9.2: any cover failure (unconfigured
				// snapshot, network, oversize, a full or closed card) leaves
				// the text-only detail and never touches done.ok/.payload.
				// The decode happens later, GUI-side, from this local file.
				abs_auth_snapshot_t cover_auth;
				if (audiobookshelf_browse_credentials(&cover_auth)) {
					char cover_error[256] = "";
					if (!abs_cover_fetch(&cover_auth, job.id, NULL, done.cover_path,
										 sizeof(done.cover_path), cover_error, sizeof(cover_error))) {
						done.cover_path[0] = '\0';
						// One worker log line for diagnosability; the reason
						// is sanitized (no URL, no token) and stays off the
						// screen -- the §9.2 cover state is text-only, not an
						// error popup.
						if (cover_error[0]) printf("abs-cover: %s\n", cover_error);
					}
					abs_profiles_snapshot_wipe(&cover_auth);
				}
				done.payload = detail;
				done.ok = true;
			}
		} else if (job.kind == JOB_LINK) {
			audiobookshelf_book_t *book = calloc(1, sizeof(*book));
			if (!book) snprintf(done.error, sizeof(done.error), "%s", tr("out_of_memory"));
			else {
				snprintf(dl_server, sizeof(dl_server), "%s", audiobookshelf_server());
				done.ok = audiobookshelf_book(job.id, book) &&
					audiobookshelf_link_local(book, job.path, dl_resume_file,
									 sizeof(dl_resume_file), &dl_seconds, &dl_finished);
				if (done.ok) dl_updated_ms = book->progress_updated_ms;
				free(book);
				// §11.5: bind an existing local copy. When the local book has
				// its own position, that position is pushed to the server's
				// queue (next sync pass). When it has none, the link imports
				// the server's checkpoint onto the local copy — the old page
				// did this through its resume-import timer; the linked book is
				// already indexed (the tap matched it), so the import is
				// immediate here, in the worker, with no shared state.
				if (done.ok) {
					char local_file[1280];
					double local_seconds = 0;
					if (audiobookdb_get_position(job.path, local_file, sizeof(local_file), &local_seconds)) {
						audiobookshelf_queue_progress(job.path, local_file, local_seconds,
													audiobookdb_is_finished(job.path), true);
						dl_resume_file[0] = '\0'; // the local position is already pending
					} else if (dl_resume_file[0]) {
						char book_path[1280];
						if (audiobookdb_book_for_file(dl_resume_file, book_path, sizeof(book_path))) {
							audiobookdb_save_position(book_path, dl_resume_file, dl_seconds);
							if (dl_finished) audiobookdb_mark_finished(book_path);
							audiobookdb_abs_checkpoint_t checkpoint;
							if (dl_updated_ms > 0 && audiobookdb_abs_get(book_path, &checkpoint))
								audiobookdb_abs_import(&checkpoint, dl_server, dl_resume_file, dl_seconds,
													   dl_finished, dl_updated_ms);
							printf("audiobookshelf: linked copy imported resume %.1f s into %s\n",
								   dl_seconds, dl_resume_file);
						}
					}
				}
			}
		}
		if (!done.ok && !done.error[0])
			snprintf(done.error, sizeof(done.error), "%s", audiobookshelf_last_error());

		if (done.ok && keep_auth.token[0] && pod_cache_row_size(job.kind)) {
			abs_nav_page_t snapshot = {.rows = job.kind == JOB_POD_SHOWS ? (void *)done.pod_shows : done.pod_episodes,
				.count = done.pod_count, .more = done.pod_more};
			strcpy(snapshot.server, done.pod_list_server); strcpy(snapshot.owner, done.pod_list_owner);
			pthread_mutex_lock(&job_lock);
			if (job.generation == browse_generation) abs_nav_cache_put(&key, pod_cache_row_size(job.kind), &snapshot);
			pthread_mutex_unlock(&job_lock);
		}
		job_result_t *payload = malloc(sizeof(*payload));
		if (payload) *payload = done;
		bool delivered = payload && gui_post(job_done_async, payload);
		if (!delivered) {
			free(payload); free(done.found_libraries); free(done.home);
			free(done.pod_shows); free(done.pod_episodes); free(done.pod_detail); free(done.removal.episodes);
			audiobookshelf_detail_free(done.payload);
		}
		if (delivered && keep_auth.token[0]) {
			for (int i = 0; i < cover_count && wifi_connected() && !http_op_cancelled(&pod_show_op); i++) {
				char cover[ABS_COVER_PATH_MAX];
				abs_cover_fetch_shelf_op(&keep_auth, cover_ids[i], &pod_show_op, cover, sizeof(cover));
			}
			if (cover_count) gui_post(pod_covers_ready, (void *)(uintptr_t)job.generation);
			if (!job.page && !job.text[0] && (job.kind == JOB_POD_SHOWS || job.kind == JOB_POD_LATEST) && wifi_connected())
				abs_episode_cleanup_deleted(&keep_auth, done.pod_list_owner, &pod_show_op);
		}
		if (delivered && job.kind == JOB_POD_PLAY && keep_auth.server[0]) {
			const char *episodes[] = {job.episode_id, job.next_episode_id};
			const char *titles[] = {job.title, job.next_title};
			for (int i = 0; i < 2 && episodes[i][0] && !http_op_cancelled(&pod_show_op); i++) {
				char path[SONIX_LINKED_PATH_MAX], error[192];
				const char *owner = done.pod_identity.owner;
				if (abs_episode_download_path(keep_auth.server, owner, job.id, episodes[i], NULL, path, sizeof(path))) continue;
				abs_download_enqueue_t req = {.profile_id = keep_auth.profile_id, .server = keep_auth.server, .owner_id = owner,
					.library_id = job.library_id, .destination = "", .item_id = job.id, .episode_id = episodes[i],
					.title = titles[i][0] ? titles[i] : episodes[i], .remote_progress = -1};
				if (!abs_download_enqueue_episode(&req, NULL, NULL, error, sizeof(error))) {
					gui_notify_popup("podcast_download_failed");
					break;
				}
			}
		}
		abs_profiles_snapshot_wipe(&keep_auth);
	}
	return NULL;
}

static void start_worker(void) {
	if (worker_started) return;
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 192 * 1024);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	pthread_t thread;
	if (pthread_create(&thread, &attr, worker_main, NULL) == 0) worker_started = true;
	pthread_attr_destroy(&attr);
}

static void page_loaded_cb(lv_event_t *e) {
	(void)e;
	if (returning_from_search) { returning_from_search = false; return; }
	if (view >= VIEW_POD_HOME) return;
	if (detail_return && detail_from_home) {
		detail_return = detail_from_home = false;
		draw_home();
		lv_obj_scroll_to_y(content, detail_scroll_y, LV_ANIM_OFF);
		return;
	}
	if (detail_return && page_items && page_count > 0) {
		// §9.2: back from the detail restores the same library, query,
		// sort/filter and page -- the retained page is that request's
		// generation, so this redraw needs no request -- and the scroll
		// offset captured when the tap left.
		detail_return = false;
		draw_books();
		lv_obj_scroll_to_y(content, detail_scroll_y, LV_ANIM_OFF);
		return;
	}
	draw_libraries();
	if (!audiobookshelf_configured() || !wifi_connected()) return;
	job_t job = {.kind = JOB_LIBRARIES, .background = library_count > 0};
	if (job.background) submit(&job); else run_loading(&job);
}

// The search field's shape: one line, card fill, caret styled for the keyboard.
// No focus callback is attached here -- each screen wires its own, since a tap
// must point that screen's keyboard at the field, not another screen's.
static lv_obj_t *make_field(lv_obj_t *parent, const char *placeholder, int y) {
	lv_obj_t *field = lv_textarea_create(parent);
	lv_textarea_set_one_line(field, true);
	lv_textarea_set_max_length(field, 1023);
	lv_textarea_set_placeholder_text(field, tr(placeholder));
	lv_obj_set_size(field, config->screen_width - 2 * config->padding, 62);
	lv_obj_set_scrollbar_mode(field, LV_SCROLLBAR_MODE_OFF);
	lv_obj_align(field, LV_ALIGN_TOP_LEFT, config->padding, y);
	lv_obj_add_style(field, &theme_style_card, 0);
	lv_obj_set_style_radius(field, 12, 0);
	lv_obj_set_style_border_width(field, 0, 0);
	lv_obj_set_style_shadow_width(field, 0, 0);
	lv_obj_set_style_pad_all(field, 14, 0);
	lv_obj_set_style_text_font(field, &font_ui_22, 0);
	keyboard_style_caret(field);
	return field;
}

void audiobookshelfpage_init(gui_config_t *cfg) {
	config = cfg;
	http_op_init(&pod_show_op);
	pod_show_op.same_origin_only = true;
	// The queue screen is an ABS-family page: built with this one so every
	// link to it (the Downloads row, a download confirm) exists up front. Its
	// engine boundary is abs_download.h only — armed at boot in main.c, before
	// any page exists.
	audiobookshelfqueue_init(cfg);
	// §9.2: the detail screen, also built with the page. The three actions
	// are this page's (they act on the tapped identity this file holds), and
	// the fetch is this page's worker (JOB_DETAIL) through the refill hook:
	// the detail screen's LOADED event is the single submission path.
	static const audiobookshelfdetail_delegate_t detail_actions = {
		.on_play = detail_action_play,
		.on_link = detail_action_link,
		.on_queue = detail_action_queue,
		.user = NULL,
	};
	audiobookshelfdetail_init(cfg, &detail_actions);
	// The screen's LOADED event is the single JOB_DETAIL submission path
	// (first open and every re-entry without a model): the hook builds the
	// job from the module's identity copy and runs it through the worker.
	static const audiobookshelfdetail_refill_t detail_refill = {.request = detail_request_cb, .user = NULL};
	audiobookshelfdetail_set_refill(&detail_refill);
	audiobookshelf_screen = lv_obj_create(NULL);
	content = settingsrow_page(audiobookshelf_screen, cfg, "audiobookshelf");
	page_title = settingsrow_page_title(audiobookshelf_screen);
	pod_bulk_button = lv_btn_create(audiobookshelf_screen);
	lv_obj_set_size(pod_bulk_button, 56, 56);
	lv_obj_set_style_bg_opa(pod_bulk_button, LV_OPA_TRANSP, 0);
	lv_obj_set_style_border_width(pod_bulk_button, 0, 0);
	lv_obj_set_style_shadow_width(pod_bulk_button, 0, 0);
	lv_obj_align(pod_bulk_button, LV_ALIGN_TOP_RIGHT, -cfg->padding, cfg->padding + cfg->top_bar_height);
	lv_obj_t *bulk_icon = lv_image_create(pod_bulk_button);
	lv_image_set_src(bulk_icon, &icon_download);
	lv_obj_add_style(bulk_icon, &theme_style_icon, 0);
	lv_obj_center(bulk_icon);
	lv_obj_add_event_cb(pod_bulk_button, pod_bulk_cb, LV_EVENT_CLICKED, NULL);
	// The picker owns the profile editor too (§11.6): its delegate tells this
	// page when a selection or new active profile needs remote state cleared and
	// libraries loaded, when an edit to the active profile must be validated in
	// place, and when the last profile was removed.
	audiobookshelfprofiles_delegate_t profiles_delegate = {
		.on_selected = profile_selected_cb,
		.on_validate = validate_profile_cb,
		.on_active_lost = active_lost_cb,
		.user = NULL,
	};
	audiobookshelfprofiles_init(cfg, &profiles_delegate);
	search_screen = lv_obj_create(NULL);
	lv_obj_add_style(search_screen, &theme_style_screen, 0);
	settingsrow_title(search_screen, config, "search");
	search_field = make_field(search_screen, "search_placeholder", settingsrow_content_top(config));
	lv_textarea_set_max_length(search_field, ABS_NAME_MAX - 1);
	lv_obj_add_state(search_field, LV_STATE_FOCUSED);
	search_keyboard = keyboard_create(search_screen, config->screen_width, 316, search_field,
		&icon_search, NULL, search_accept_cb, NULL);
	switcher_attach_back_gesture(search_screen);
	start_worker();
	draw_libraries();
	lv_obj_add_event_cb(audiobookshelf_screen, page_loaded_cb, LV_EVENT_SCREEN_LOADED, NULL);
	switcher_set_back_guard(audiobookshelf_screen, back_guard);
	switcher_attach_back_gesture(audiobookshelf_screen);
	player_sheet_attach_drag(audiobookshelf_screen, true);
	player_sheet_attach_drag(content, true);
	// §8.5 line 587: the per-job completion watcher. Started with the page so
	// a download finishes (and its import scan fires) whichever screen the
	// user is on; crossings also re-count the Downloads badge. One cheap
	// engine-bit read per tick; observations only at crossings or enqueues.
	queue_watch_busy = abs_download_busy();
	downloads_badge_dirty = true; // count whatever the last session left behind
	queue_watch_timer = lv_timer_create(queue_watch_cb, 500, NULL);
}

// ---------------------------------------------------------------------------
// Search screen flow (§10.1): the field starts with the running search so it
// can be refined; an empty submission returns to ordinary items, with the
// page reset that a search change carries (§10.2).
// ---------------------------------------------------------------------------
