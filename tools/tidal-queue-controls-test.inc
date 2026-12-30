// Included by tidalkeep-test.c to share its real card and controllable fetch.
#include "src/system/device/sysinfo.h"

static bool low_space;
static int source_bits = 16, source_rate = 44100;
int decoder_source_bits(const decoder_t *dec) { (void)dec; return source_bits; }
int decoder_sample_rate(const decoder_t *dec) { (void)dec; return source_rate; }
bool sysinfo_sd_usage(sysinfo_storage_t *usage) {
	*usage = (sysinfo_storage_t){.present = true, .free = low_space ? 0 : 1024ULL * 1024 * 1024};
	return true;
}

static void test_cd_format(void) {
	// The manifest can omit or misstate the real sample format.
	static const struct { const char *ext; int bits, rate; } mismatch[] = {
		{"flac", 24, 44100}, {"flac", 16, 96000}, {"flac", 16, 32000}, {"m4a", 16, 44100},
	};
	for (size_t i = 0; i < sizeof(mismatch) / sizeof(*mismatch); i++) {
		tidal_track_t t = track(210 + i, 1);
		char path[512];
		make_file(t.id, mismatch[i].ext);
		assert(tidalcache_find(t.id, path, sizeof(path)));
		source_bits = mismatch[i].bits;
		source_rate = mismatch[i].rate;
		assert(!tidalcache_keep_quality(&t, path, true, TIDAL_QUALITY_LOSSLESS, NULL, false));
		assert(!tidalcache_is_kept(t.id));
	}
	source_bits = 16;
	source_rate = 44100;
}

bool http_request(const char *url, const http_req_t *req, char **out, size_t *len, size_t limit, int timeout, int *status) {
	assert(!"unexpected HTTP request in queue test");
	return false;
}

static void block_transfer(long id) {
	pthread_mutex_lock(&fetch_lock);
	hold_fetch = true;
	fetch_waiting = false;
	enqueue_track(id, 1);
	struct timespec deadline;
	clock_gettime(CLOCK_REALTIME, &deadline);
	deadline.tv_sec += 5;
	while (!fetch_waiting) assert(pthread_cond_timedwait(&fetch_gate, &fetch_lock, &deadline) == 0);
	pthread_mutex_unlock(&fetch_lock);
}

static void release_transfer(void) {
	pthread_mutex_lock(&fetch_lock);
	hold_fetch = false;
	pthread_cond_signal(&fetch_gate);
	pthread_mutex_unlock(&fetch_lock);
}

static void test_queue_controls(void) {
	fetched_count = 0;
	assert(tidalkeep_set_quality(TIDAL_QUALITY_HIRES));
	block_transfer(201);
	unsigned first = tidalkeep_begin_collection();
	assert(first && !tidalkeep_begin_collection());
	tidal_track_t other = track(202, 2);
	assert(tidalkeep_collect(first, &other) == TIDALKEEP_ADDED);
	tidalkeep_state_t state = tidalkeep_state();
	tidalkeep_row_t a, b;
	assert(tidalkeep_row(state.revision, 0, &a) && a.id == 201 && a.quality == TIDAL_QUALITY_HIRES);
	assert(tidalkeep_row(state.revision, 1, &b) && b.id == 202 && b.quality == TIDAL_QUALITY_HIRES);
	assert(!tidalkeep_row(state.revision, 2, &b));
	assert(tidalkeep_cancel(b.ticket) && !tidalkeep_cancel(b.ticket));
	assert(!tidalkeep_row(state.revision, 0, &b));
	assert(tidalkeep_state().current == 201);
	assert(tidalkeep_collect(first, &other) == TIDALKEEP_ADDED);
	tidalkeep_cancel_all();
	assert(!tidalkeep_collecting(first) && !tidalkeep_state().active);
	assert(tidalkeep_state().failed == 0 && !tidalcache_is_kept(201));

	// Restart while the cancelled executor is still returning its old bytes.
	tidalkeep_pause(true);
	unsigned second = tidalkeep_begin_collection();
	assert(second && second != first && !tidalkeep_end_collection(first));
	assert(tidalkeep_collect(first, &other) == TIDALKEEP_REJECTED);
	enqueue_track(201, 1);
	assert(!tidalkeep_cancel(a.ticket));
	assert(tidalkeep_set_quality(TIDAL_QUALITY_LOSSLESS));
	assert(tidalkeep_collect(second, &other) == TIDALKEEP_ADDED);
	assert(tidalkeep_end_collection(second));
	state = tidalkeep_state();
	assert(state.paused && state.pending == 2 && !state.current && !state.collecting);
	for (int i = 0; i < 2; i++) {
		assert(tidalkeep_row(state.revision, i, &b));
		assert(b.quality == TIDAL_QUALITY_LOSSLESS && b.id == 201 + i);
	}
	release_transfer();
	tidalkeep_pause(false);
	drain(&state);
	assert(fetched_count == 3 && !state.failed);
	assert(tidalcache_kept_quality(201) == TIDAL_QUALITY_LOSSLESS);
	assert(tidalcache_kept_quality(202) == TIDAL_QUALITY_LOSSLESS);

	assert(tidalkeep_set_quality(TIDAL_QUALITY_HIRES));
	block_transfer(203);
	enqueue_track(204, 2);
	assert(tidalkeep_set_quality(TIDAL_QUALITY_LOSSLESS));
	release_transfer();
	drain(&state);
	assert(tidalcache_kept_quality(203) == TIDAL_QUALITY_LOSSLESS);
	assert(tidalcache_kept_quality(204) == TIDAL_QUALITY_LOSSLESS);
	assert(fetched_count == 6);

	block_transfer(205);
	state = tidalkeep_state();
	assert(tidalkeep_row(state.revision, 0, &a) && tidalkeep_cancel(a.ticket));
	enqueue_track(206, 2);
	release_transfer();
	drain(&state);
	assert(!state.failed && !tidalcache_is_kept(205) && tidalcache_is_kept(206));
	assert(tidalcache_is_kept(201));

	assert(tidalkeep_set_quality(TIDAL_QUALITY_HIRES));
	fail_next = 5;
	enqueue_track(207, 1);
	drain(&state);
	assert(state.failed == 1 && tidalkeep_quality_count(TIDAL_QUALITY_HIRES) == 1);
	assert(tidalkeep_set_quality(TIDAL_QUALITY_LOSSLESS));
	assert(tidalkeep_quality_count(TIDAL_QUALITY_LOSSLESS) == 1);
	tidalkeep_retry_failed();
	drain(&state);
	assert(!state.failed && tidalcache_kept_quality(207) == TIDAL_QUALITY_LOSSLESS);

	int before = fetched_count;
	low_space = true;
	enqueue_track(208, 1);
	enqueue_track(209, 2);
	for (int i = 0; i < 500 && !tidalkeep_state().storage_paused; i++) usleep(10000);
	state = tidalkeep_state();
	assert(state.storage_paused && state.paused && state.pending == 2 && !state.failed);
	assert(fetched_count == before && tidalkeep_row(state.revision, 0, &a) && a.id == 208);
	low_space = false;
	tidalkeep_pause(false);
	drain(&state);
	assert(!state.failed && !state.storage_paused && fetched_count == before + 2);
	assert(tidalcache_is_kept(208) && tidalcache_is_kept(209));
	test_cd_format();
}
