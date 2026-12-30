#ifndef TIDALKEEP_H
#define TIDALKEEP_H

#include <stdbool.h>

#include "src/system/streaming/tidal.h"

// ---------------------------------------------------------------------------
// The Tidal download queue: the "download" behind the per-track and
// per-album menu entries.
//
// tidalcache downloads while it plays; this queue downloads without playing,
// one track at a time on its own thread, and marks every finished track
// "kept" so the cache's clearing rules leave it alone (see tidalcache.h).
//
// The queue lives in memory: what is already finished is on the card and
// survives a restart, while an interrupted batch has to be asked for again
// (the album entry is still there to tap). Failed items can be retried.
// ---------------------------------------------------------------------------

typedef struct {
	int pending;  // queued, not yet attempted
	int done;     // finished and kept in this session
	int failed;   // gave up after the retry budget
	long current; // the track downloading right now, 0 when none
	bool active;  // outstanding work, including paused and collecting
	bool paused, collecting, storage_paused;
	unsigned revision;
} tidalkeep_state_t;

typedef enum {
	TIDALKEEP_REJECTED, // allocation failed or worker unavailable
	TIDALKEEP_SKIPPED,  // already kept, in flight, queued, or not streamable
	TIDALKEEP_ADDED,
} tidalkeep_enqueue_result_t;

tidalkeep_enqueue_result_t tidalkeep_enqueue(const tidal_track_t *track);
tidalkeep_enqueue_result_t tidalkeep_enqueue_quality(const tidal_track_t *track, int quality, bool replace);
tidalkeep_enqueue_result_t tidalkeep_enqueue_batch(const tidal_track_t *track, int quality, bool replace, bool playlist);
// True for Sonix-owned downloads made with a different (or unrecorded) setting.
bool tidalkeep_quality_differs(int kept_quality, int requested_quality);

// A snapshot of the queue, safe to call from the GUI thread.
tidalkeep_state_t tidalkeep_state(void);

// Rows are current first, then queued and failed. A ticket identifies one
// enqueue, even if the same track is cancelled and added again under a menu.
typedef struct {
	long id;
	unsigned ticket;
	char title[2 * TIDAL_TITLE_MAX + 4];
	int quality;
	bool finishing;
} tidalkeep_row_t;

bool tidalkeep_row(unsigned revision, int index, tidalkeep_row_t *out);
int tidalkeep_quality_count(int quality);
bool tidalkeep_cancel(unsigned ticket);
void tidalkeep_cancel_all(void);
void tidalkeep_pause(bool pause);

// Cancel-all invalidates the producer under the same lock as insertion.
unsigned tidalkeep_begin_collection(void);
bool tidalkeep_collecting(unsigned token);
tidalkeep_enqueue_result_t tidalkeep_collect(unsigned token, const tidal_track_t *track);
bool tidalkeep_end_collection(unsigned token);

// Puts every failed item back on the queue.
void tidalkeep_retry_failed(void);

// Runs on the worker thread when the queue drains: nothing pending, no
// download in flight. Register from the GUI; bounce to the GUI thread with
// gui_post() before touching widgets.
typedef void (*tidalkeep_done_cb_t)(void);
void tidalkeep_set_done_cb(tidalkeep_done_cb_t cb);

// Test seam: replaces the per-track fetch. Set before starting the worker.
// Never call in production code.
typedef bool (*tidalkeep_fetch_t)(const tidal_track_t *track, int quality, char *path_out, size_t size, bool *complete_transfer);
void tidalkeep_set_executor(tidalkeep_fetch_t fn);

typedef enum { TIDALKEEP_IDLE, TIDALKEEP_QUEUED, TIDALKEEP_ACTIVE } tidalkeep_activity_t;
// Query by track ID, or by album ID when track_id is zero.
tidalkeep_activity_t tidalkeep_activity(long track_id, const char *album_id);

int tidalkeep_quality(void);
bool tidalkeep_low_space(void);
// A nonzero token belongs to the album collector. Only the keep worker uses zero.
bool tidalkeep_import_active(unsigned token);
// Return 1 for a new link, 0 for an obsolete request or -1 on a card error.
int tidalkeep_publish_import(const tidal_track_t *track, const char *path, unsigned token);
// Retarget unfinished transfers. An explicitly confirmed replacement keeps its approved quality.
bool tidalkeep_set_quality(int value);

#endif /* TIDALKEEP_H */
