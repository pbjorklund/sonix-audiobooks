#include "tidalkeep.h"
#include "tidal_import.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/system/core/config.h"
#include "src/system/core/utils.h"
#include "src/system/device/sysinfo.h"
#include "src/system/net/network_ready.h"
#include "src/system/streaming/tidalcache.h"

#define TIDALKEEP_ATTEMPTS 5
#define TIDALKEEP_RETRY_DELAY_SECS 2

typedef struct {
	tidal_track_t track;
	int attempts, quality, replace_quality;
	bool playlist, promote, collected;
	unsigned ticket;
} tidalkeep_item_t;

typedef struct keep_node {
	tidalkeep_item_t item;
	struct keep_node *next;
} keep_node_t;

typedef struct {
	keep_node_t *head, *tail;
	int count;
} keep_list_t;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static keep_list_t queue, failed;
static keep_node_t *current;
static const tidal_track_t *linking; // Reserved by the album collector during a marker write.
static http_op_t transfer = {.mutex = PTHREAD_MUTEX_INITIALIZER, .active_fd = -1};
static bool started, paused, finishing, storage_paused;
static int done_count, collection_quality;
static unsigned revision, next_ticket, collection;
static tidalkeep_done_cb_t done_cb;
static void *worker_main(void *unused);

static unsigned new_ticket(void) {
	if (!++next_ticket) ++next_ticket;
	return next_ticket;
}

static void push(keep_list_t *list, keep_node_t *node) {
	node->next = NULL;
	if (list->tail) list->tail->next = node;
	else list->head = node;
	list->tail = node;
	list->count++;
}

static keep_node_t *pop(keep_list_t *list) {
	keep_node_t *node = list->head;
	list->head = node->next;
	if (!list->head) list->tail = NULL;
	list->count--;
	return node;
}

static bool discard(keep_list_t *list, unsigned ticket, long id) {
	keep_node_t *prev = NULL;
	for (keep_node_t *node = list->head; node; prev = node, node = node->next) {
		if (ticket ? node->item.ticket != ticket : node->item.track.id != id) continue;
		if (prev) prev->next = node->next;
		else list->head = node->next;
		if (list->tail == node) list->tail = prev;
		list->count--;
		free(node);
		return true;
	}
	return false;
}

// The sole worker holds a value copy outside the lock. Detaching its node
// immediately lets a fresh request for the same track get a different ticket.
static bool interrupt_current(bool requeue) {
	if (!current || (finishing && requeue)) return false;
	http_op_cancel(&transfer);
	if (requeue) {
		current->next = queue.head;
		queue.head = current;
		if (!queue.tail) queue.tail = current;
		queue.count++;
	} else free(current);
	current = NULL;
	pthread_cond_signal(&wake);
	return true;
}

int tidalkeep_quality(void) {
	long value = config_get_int("tidal", "download_quality", TIDAL_QUALITY_LOSSLESS);
	return value >= TIDAL_QUALITY_LOW && value <= TIDAL_QUALITY_HIRES ? (int)value : TIDAL_QUALITY_LOSSLESS;
}

bool tidalkeep_set_quality(int value) {
	if (value < TIDAL_QUALITY_LOW || value > TIDAL_QUALITY_HIRES) return false;
	int previous = tidalkeep_quality();
	config_set_int("tidal", "download_quality", value);
	if (tidalkeep_quality() != value || !config_save()) {
		config_set_int("tidal", "download_quality", previous);
		return false;
	}
	pthread_mutex_lock(&lock);
	collection_quality = value;
	if (current && current->item.quality != value && current->item.replace_quality == TIDALCACHE_QUALITY_NONE)
		interrupt_current(true);
	keep_list_t *lists[] = {&queue, &failed};
	for (int i = 0; i < 2; i++) {
		for (keep_node_t *n = lists[i]->head; n; n = n->next) {
			if (n->item.replace_quality != TIDALCACHE_QUALITY_NONE || n->item.quality == value) continue;
			n->item.quality = value;
			n->item.attempts = 0;
		}
	}
	revision++;
	pthread_mutex_unlock(&lock);
	return true;
}

void tidalkeep_pause(bool pause) {
	pthread_mutex_lock(&lock);
	paused = pause;
	if (!pause) storage_paused = false;
	if (paused) interrupt_current(true);
	revision++;
	pthread_cond_signal(&wake);
	pthread_mutex_unlock(&lock);
}

int tidalkeep_quality_count(int quality) {
	pthread_mutex_lock(&lock);
	int count = current && current->item.quality == quality;
	for (keep_node_t *n = queue.head; n; n = n->next) count += n->item.quality == quality;
	for (keep_node_t *n = failed.head; n; n = n->next) count += n->item.quality == quality;
	pthread_mutex_unlock(&lock);
	return count;
}

bool tidalkeep_cancel(unsigned ticket) {
	if (!ticket) return false;
	pthread_mutex_lock(&lock);
	bool found = current && current->item.ticket == ticket ? !finishing && interrupt_current(false) :
		discard(&queue, ticket, 0) || discard(&failed, ticket, 0);
	if (found) revision++;
	pthread_mutex_unlock(&lock);
	return found;
}

void tidalkeep_cancel_all(void) {
	pthread_mutex_lock(&lock);
	collection = 0;
	storage_paused = false;
	interrupt_current(false);
	while (queue.head) free(pop(&queue));
	while (failed.head) free(pop(&failed));
	revision++;
	pthread_mutex_unlock(&lock);
}

unsigned tidalkeep_begin_collection(void) {
	pthread_mutex_lock(&lock);
	unsigned token = 0;
	if (!collection) {
		collection = token = new_ticket();
		collection_quality = tidalkeep_quality();
		revision++;
	}
	pthread_mutex_unlock(&lock);
	return token;
}

bool tidalkeep_collecting(unsigned token) {
	pthread_mutex_lock(&lock);
	bool valid = token && token == collection;
	pthread_mutex_unlock(&lock);
	return valid;
}

bool tidalkeep_end_collection(unsigned token) {
	pthread_mutex_lock(&lock);
	bool valid = token && token == collection;
	if (valid) {
		collection = 0;
		revision++;
	}
	pthread_mutex_unlock(&lock);
	return valid;
}

static bool fetch_default(const tidal_track_t *track, int quality, char *path, size_t size, bool *complete_transfer) {
	tidal_stream_t *stream = calloc(1, sizeof(*stream));
	if (!stream) return false;
	bool ok = tidal_track_stream_quality(track->id, quality, stream, &transfer);
	// Reject an explicit mismatch before downloading. The decoder also checks the file.
	if (quality == TIDAL_QUALITY_LOSSLESS && ((stream->bit_depth && stream->bit_depth != 16) ||
		(stream->sample_rate && stream->sample_rate != 44100))) ok = false;
	if (ok && !http_op_cancelled(&transfer))
		ok = tidalcache_download(track->id, stream, path, size, complete_transfer, &transfer);
	free(stream);
	return ok;
}

static tidalkeep_fetch_t fetch = fetch_default;

void tidalkeep_set_executor(tidalkeep_fetch_t fn) { fetch = fn ? fn : fetch_default; }
void tidalkeep_set_done_cb(tidalkeep_done_cb_t cb) { done_cb = cb; }

static bool is_queued(long id) {
	if ((current && current->item.track.id == id) || (linking && linking->id == id)) return true;
	for (keep_node_t *node = queue.head; node; node = node->next)
		if (node->item.track.id == id) return true;
	return false;
}

bool tidalkeep_quality_differs(int kept_quality, int requested_quality) {
	return kept_quality >= TIDALCACHE_QUALITY_UNKNOWN && kept_quality != requested_quality;
}

static tidalkeep_enqueue_result_t enqueue_quality(const tidal_track_t *track, int quality, bool replace,
		bool playlist, bool album, unsigned token) {
	if (!track || track->id <= 0 || !track->streamable || (!token && (quality < TIDAL_QUALITY_LOW || quality > TIDAL_QUALITY_HIRES)))
		return TIDALKEEP_SKIPPED;
	int kept_quality = replace ? tidalcache_kept_quality(track->id) : TIDALCACHE_QUALITY_NONE;
	bool promote = album && tidalcache_is_playlist_only(track->id);
	bool replace_existing = replace && tidalkeep_quality_differs(kept_quality, quality);
	if (!replace_existing && !promote && tidalcache_is_kept(track->id)) return TIDALKEEP_SKIPPED;

	pthread_mutex_lock(&lock);
	if (token && token != collection) {
		pthread_mutex_unlock(&lock);
		return TIDALKEEP_REJECTED;
	}
	if (is_queued(track->id)) {
		pthread_mutex_unlock(&lock);
		return TIDALKEEP_SKIPPED;
	}
	keep_node_t *node = malloc(sizeof(*node));
	if (node && !started) {
		pthread_t thread;
		if (pthread_create(&thread, NULL, worker_main, NULL) == 0) {
			pthread_detach(thread);
			started = true;
		}
	}
	if (!node || !started) {
		free(node);
		pthread_mutex_unlock(&lock);
		return TIDALKEEP_REJECTED;
	}
	discard(&failed, 0, track->id);
	node->item = (tidalkeep_item_t){.track = *track, .quality = token ? collection_quality : quality,
		.replace_quality = replace_existing ? kept_quality : TIDALCACHE_QUALITY_NONE,
		.playlist = playlist, .promote = promote, .collected = token != 0, .ticket = new_ticket()};
	push(&queue, node);
	revision++;
	if (!paused) pthread_cond_signal(&wake);
	pthread_mutex_unlock(&lock);
	return TIDALKEEP_ADDED;
}

tidalkeep_enqueue_result_t tidalkeep_collect(unsigned token, const tidal_track_t *track) {
	if (!token) return TIDALKEEP_REJECTED;
	return enqueue_quality(track, 0, false, false, false, token);
}

tidalkeep_enqueue_result_t tidalkeep_enqueue_quality(const tidal_track_t *track, int quality, bool replace) {
	bool playlist = replace && track && tidalcache_is_playlist_only(track->id);
	return enqueue_quality(track, quality, replace, playlist, false, 0);
}

tidalkeep_enqueue_result_t tidalkeep_enqueue_batch(const tidal_track_t *track, int quality, bool replace, bool playlist) {
	return enqueue_quality(track, quality, replace, playlist, !playlist, 0);
}

tidalkeep_enqueue_result_t tidalkeep_enqueue(const tidal_track_t *track) {
	return enqueue_quality(track, tidalkeep_quality(), false, false, false, 0);
}

tidalkeep_state_t tidalkeep_state(void) {
	pthread_mutex_lock(&lock);
	tidalkeep_state_t state = {
		.pending = queue.count, .done = done_count, .failed = failed.count,
		.current = current ? current->item.track.id : 0,
		.active = queue.head || current || collection || linking,
		.paused = paused, .storage_paused = storage_paused, .collecting = collection != 0, .revision = revision,
	};
	pthread_mutex_unlock(&lock);
	return state;
}

bool tidalkeep_row(unsigned expected, int index, tidalkeep_row_t *out) {
	if (!out || index < 0) return false;
	pthread_mutex_lock(&lock);
	keep_node_t *n = NULL;
	if (expected == revision) {
		if (current && index-- == 0) n = current;
		else {
			if (index < queue.count) n = queue.head;
			else { n = failed.head; index -= queue.count; }
			while (n && index-- > 0) n = n->next;
		}
	}
	if (n) {
		*out = (tidalkeep_row_t){.id = n->item.track.id, .ticket = n->item.ticket, .quality = n->item.quality,
			.finishing = n == current && finishing};
		const tidal_track_t *track = &n->item.track;
		snprintf(out->title, sizeof(out->title), "%s%s%s", track->title, track->album[0] ? " · " : "", track->album);
	}
	bool found = n != NULL;
	pthread_mutex_unlock(&lock);
	return found;
}

tidalkeep_activity_t tidalkeep_activity(long track_id, const char *album_id) {
	bool by_album = !track_id && album_id && *album_id;
	if (track_id <= 0 && !by_album) return TIDALKEEP_IDLE;
	pthread_mutex_lock(&lock);
	tidalkeep_activity_t state = TIDALKEEP_IDLE;
	if ((current && (by_album ? !strcmp(current->item.track.album_id, album_id) : current->item.track.id == track_id)) ||
		(linking && (by_album ? !strcmp(linking->album_id, album_id) : linking->id == track_id))) {
		state = TIDALKEEP_ACTIVE;
	} else {
		for (keep_node_t *node = queue.head; node; node = node->next) {
			const tidal_track_t *track = &node->item.track;
			if (by_album ? !strcmp(track->album_id, album_id) : track->id == track_id) {
				state = TIDALKEEP_QUEUED;
				break;
			}
		}
	}
	pthread_mutex_unlock(&lock);
	return state;
}

void tidalkeep_retry_failed(void) {
	pthread_mutex_lock(&lock);
	while (failed.head) {
		keep_node_t *node = pop(&failed);
		node->item.attempts = 0;
		push(&queue, node);
	}
	revision++;
	pthread_cond_signal(&wake);
	pthread_mutex_unlock(&lock);
}

// Once publication starts, let the atomic card update finish. Never publish
// bytes returned by an interrupted request, even if its socket was already closed.
static bool begin_publish(void) {
	pthread_mutex_lock(&lock);
	bool valid = current != NULL;
	if (valid) {
		finishing = true;
		revision++;
	}
	pthread_mutex_unlock(&lock);
	return valid;
}

// Leave working room for the card databases. Do not spend the retry budget
// on every remaining track when a large album batch fills the card.
bool tidalkeep_low_space(void) {
	sysinfo_storage_t usage;
	return sysinfo_sd_usage(&usage) && usage.free < 64ULL * 1024 * 1024;
}

bool tidalkeep_import_active(unsigned token) {
	return token ? tidalkeep_collecting(token) : !http_op_cancelled(&transfer);
}

int tidalkeep_publish_import(const tidal_track_t *track, const char *path, unsigned token) {
	if (tidalcache_is_kept(track->id)) return 0;
	if (tidalkeep_low_space()) return -1;
	if (!token) {
		if (!begin_publish()) return 0;
		return tidalcache_link_import(track, path) ? 1 : -1;
	}
	// Recheck after the decoder probe. Do not hold the queue lock over card I/O.
	pthread_mutex_lock(&lock);
	bool valid = token == collection && !linking && !is_queued(track->id);
	if (valid) linking = track;
	pthread_mutex_unlock(&lock);
	if (!valid) return 0;
	bool ok = tidalcache_link_import(track, path);
	pthread_mutex_lock(&lock);
	linking = NULL;
	if (ok) discard(&failed, 0, track->id);
	revision++;
	pthread_cond_signal(&wake);
	pthread_mutex_unlock(&lock);
	return ok ? 1 : -1;
}

static bool keep_one(const tidalkeep_item_t *item, bool *full) {
	const tidal_track_t *track = &item->track;
	tidalcache_wait_idle();
	if (http_op_cancelled(&transfer)) return false;
	char path[512] = "", old[512] = "";
	bool replace = item->replace_quality != TIDALCACHE_QUALITY_NONE;
	if (replace) {
		if (tidalcache_kept_quality(track->id) != item->replace_quality || !tidalcache_find(track->id, old, sizeof(old)))
			return true;
	} else if (item->promote) {
		return begin_publish() && tidalcache_promote_playlist_track(track);
	} else if (tidalcache_is_kept(track->id)) return true;

	if (tidalkeep_low_space()) { *full = true; return false; }
	if (!replace) {
		// Album collection already checked the whole page on its own worker.
		int linked = 0;
		if (!item->collected && !tidal_import_link(track, 1, 0, &linked)) linked = -1;
		if (!linked && !http_op_cancelled(&transfer) && tidalcache_find_reusable(track, item->quality, path))
			linked = tidalkeep_publish_import(track, path, 0);
		if (linked < 0) { *full = tidalkeep_low_space(); return false; }
		if (linked || tidalcache_is_kept(track->id)) return true;
		if (tidalkeep_low_space()) { *full = true; return false; }
		path[0] = 0;
	}
	bool complete = false;
	if (http_op_cancelled(&transfer)) return false;
	bool ok = fetch(track, item->quality, path, sizeof(path), &complete) && path[0] && begin_publish() &&
		tidalcache_keep_quality(track, path, complete, item->quality, replace ? old : NULL, item->playlist);
	if (!ok && !http_op_cancelled(&transfer)) *full = tidalkeep_low_space();
	return ok;
}

static void wait_retry(void) {
	struct timespec until;
	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += TIDALKEEP_RETRY_DELAY_SECS;
	while (pthread_cond_timedwait(&wake, &lock, &until) == 0 && current) { /* preserve the retry deadline */ }
}

static void *worker_main(void *unused) {
	(void)unused;
	thread_be_background("tidal keep");
	for (;;) {
		pthread_mutex_lock(&lock);
		while (!queue.head || paused || (linking && queue.head->item.track.id == linking->id))
			pthread_cond_wait(&wake, &lock);
		if (!network_ready()) {
			wait_retry();
			pthread_mutex_unlock(&lock);
			continue;
		}
		http_op_clear(&transfer);
		current = pop(&queue);
		finishing = false;
		revision++;
		tidalkeep_item_t item = current->item;
		pthread_mutex_unlock(&lock);

		bool full = false;
		bool ok = keep_one(&item, &full);
		if (ok && !http_op_cancelled(&transfer)) tidalcache_download_extras(&item.track);
		bool offline = !network_ready();
		bool retry = !ok && (offline || item.attempts + 1 < TIDALKEEP_ATTEMPTS);
		pthread_mutex_lock(&lock);
		if (current && full) {
			finishing = false;
			paused = storage_paused = true;
			interrupt_current(true);
			revision++;
		} else if (current && retry) {
			if (finishing) revision++;
			finishing = false;
			wait_retry();
		}
		if (!current) {
			pthread_mutex_unlock(&lock);
			continue;
		}
		if (ok) {
			done_count++;
			free(current);
		} else {
			if (!offline) current->item.attempts++;
			push(retry ? &queue : &failed, current);
		}
		current = NULL;
		revision++;
		bool drained = !queue.head && !collection;
		tidalkeep_done_cb_t cb = done_cb;
		pthread_mutex_unlock(&lock);
		if (drained && cb) cb();
	}
	return NULL;
}
