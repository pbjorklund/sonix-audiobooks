#include "src/system/streaming/abs_episode_bulk.h"
#include "src/system/streaming/abs_episode_auto.h"
#include "src/system/library/audiobookdb.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// A full show has 1000 eligible rows. Latest sees one local finish and one saved row in its first 50.
enum { CATALOGUE_SIZE = 1002 };
static bool progress_ok = true, fail_second_page;
static int latest_calls, first_episode;
static bool saved_first, replacement_ready, playing, started, heard, removed;

static void episode_row(abs_episode_row_t *row, int i, bool latest) {
	*row = (abs_episode_row_t){0};
	strcpy(row->show_id, latest && i % 2 ? "another-show" : "show");
	snprintf(row->episode_id, sizeof(row->episode_id), "episode-%d", i);
	snprintf(row->title, sizeof(row->title), "Episode %d", i);
}

int audiobookshelf_show_episodes(const abs_auth_snapshot_t *auth, const char *show,
	http_op_t *op, abs_episode_row_t **out, int *status_out) {
	(void)auth; (void)op; (void)status_out;
	assert(!strcmp(show, "show"));
	*out = calloc(CATALOGUE_SIZE, sizeof(**out));
	assert(*out);
	for (int i = 0; i < CATALOGUE_SIZE; i++) episode_row(&(*out)[i], i, false);
	return CATALOGUE_SIZE;
}

int audiobookshelf_latest_episodes(const abs_auth_snapshot_t *auth, const char *library,
	int page, abs_episode_row_t *out, int cap, bool *more, http_op_t *op) {
	(void)auth; (void)op;
	assert(!strcmp(library, "library"));
	// Simulate a source that keeps offering full pages past the Latest window.
	latest_calls++;
	assert(cap > 0 && cap <= ABS_PAGE_LIMIT && page >= 0 && page <= 1);
	if (fail_second_page && page == 1) return -1;
	int n = 0;
	for (int i = first_episode + page * cap; n < cap && i < CATALOGUE_SIZE; i++) episode_row(&out[n++], i, true);
	*more = n == cap;
	return n;
}

bool audiobookshelf_episode_progress(const abs_auth_snapshot_t *auth, http_op_t *op, char *owner, abs_progress_page_t *page) {
	(void)auth; (void)op; (void)page;
	strcpy(owner, "owner");
	return true;
}
void audiobookshelf_progress_free(abs_progress_page_t *page) { (void)page; }

bool audiobookshelf_episode_badges(const abs_auth_snapshot_t *auth, const char *owner,
	abs_episode_row_t *rows, int count, http_op_t *op, const abs_progress_page_t *progress, unsigned generation) {
	(void)auth; (void)op;
	if (!rows) return generation == abs_download_card_generation() && count == 0 && progress_ok;
	assert(!generation);
	assert(progress && !strcmp(owner, "owner") && count == CATALOGUE_SIZE);
	rows[0].in_progress = true;
	rows[1].finished = true;
	return progress_ok;
}

bool audiobookdb_episode_get(const abs_episode_manifest_t *id, abs_episode_checkpoint_t *out, unsigned *generation) {
	(void)generation;
	assert(!strcmp(id->server, "http://example.test") && !strcmp(id->owner, "owner"));
	// Latest already filters server-finished episodes. A pending local finish
	// can be newer than that server list; a synced local checkpoint cannot.
	if (!strcmp(id->episode, "episode-1")) *out = (abs_episode_checkpoint_t){.dirty = true, .finished = true};
	else if (!strcmp(id->episode, "episode-3")) *out = (abs_episode_checkpoint_t){.finished = true};
	else if ((started || heard) && !strcmp(id->episode, "episode-101"))
		*out = (abs_episode_checkpoint_t){.seconds = 15, .finished = heard};
	else return false;
	return true;
}

bool abs_episode_download_path(const char *server, const char *owner, const char *show,
	const char *episode, abs_episode_manifest_t *out, char *path, size_t cap) {
	assert(!strcmp(server, "http://example.test") && !strcmp(owner, "owner"));
	if (saved_first && !strcmp(episode, "episode-101")) {
		if (out) { strcpy(out->server, server); strcpy(out->owner, owner); strcpy(out->show, show); strcpy(out->episode, episode); }
		snprintf(path, cap, "episode.mp3");
		return true;
	}
	return !strcmp(episode, "episode-2") || (replacement_ready && !strcmp(episode, "episode-102"));
}

#include "audiobookshelf-auto-test.inc"

int main(int argc, char **argv) {
	assert(argc == 3);
	bool latest = !strcmp(argv[2], "latest");
	const char *show = latest ? "" : "show";
	abs_auth_snapshot_t auth = {.profile_id = "profile", .server = "http://example.test"};
	abs_download_config_t cfg = {.sd_root = argv[1]};
	if (!strcmp(argv[2], "upgrade")) return test_auto_upgrade(&cfg, &auth);
	assert(abs_download_init(&cfg));
	if (!strcmp(argv[2], "auto")) return test_auto(&cfg, &auth);
	int queued = -1;
	if (latest) {
		fail_second_page = true;
		assert(!abs_episode_queue_unfinished(&auth, "owner", "library", show, NULL, &queued));
		assert(queued == ABS_PAGE_LIMIT - 2);
		fail_second_page = false;
	} else {
		progress_ok = false;
		assert(!abs_episode_queue_unfinished(&auth, "owner", "library", show, NULL, &queued));
		assert(!queued);
		progress_ok = true;
	}
	assert(abs_episode_queue_unfinished(&auth, "owner", "library", show, NULL, &queued));
	assert(queued == (latest ? 50 - ABS_PAGE_LIMIT : 1000));
	assert(abs_episode_queue_unfinished(&auth, "owner", "library", show, NULL, &queued) && !queued);
	abs_download_quiesce_storage();
	assert(abs_download_init(&cfg));
	abs_download_snapshot_t snap = {0};
	int expected_count = latest ? 48 : 1000;
	assert(abs_download_snapshot(&snap) && snap.job_count == expected_count);
	for (int i = 0; i < snap.job_count; i++) {
		int index = i == 0 ? 0 : i + 2;
		abs_episode_row_t expected;
		episode_row(&expected, index, latest);
		assert(!strcmp(snap.jobs[i].item_id, expected.show_id));
		assert(!strcmp(snap.jobs[i].episode_id, expected.episode_id));
		assert(!strcmp(snap.jobs[i].owner_id, "owner"));
	}
	abs_download_snapshot_release(&snap);
	abs_download_quiesce_storage();
	printf("%s: %d unique unfinished jobs survived reopening the queue\n", argv[2], expected_count);
}
