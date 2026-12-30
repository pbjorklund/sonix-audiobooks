#include "src/system/db/sqlite3.h"
#include "src/system/audio/audio.h"

audio_status_t audio_get_status(void) { return AUDIO_STATUS_STOPPED; }

void audio_get_current_file(char *out, size_t cap) { assert(cap); *out = 0; }
bool abs_episode_playback_active(const abs_episode_manifest_t *id) { (void)id; return playing; }
bool abs_episode_download_remove(const char *server, const char *owner, const char *show,
	const char *episode, const char *playing) {
	assert(!strcmp(server, "http://example.test") && !strcmp(owner, "owner") && !*playing);
	assert(!strcmp(show, "another-show") && !strcmp(episode, "episode-101") && !removed);
	removed = true;
	return true;
}

static void queued_ids(const int *ids, int count) {
	abs_download_snapshot_t snap = {0};
	assert(abs_download_snapshot(&snap));
	int n = 0;
	for (int i = 0; i < snap.job_count; i++) {
		const abs_download_job_t *j = &snap.jobs[i];
		if (j->state == ABS_DL_CANCELLED) continue;
		assert(n < count && j->state == ABS_DL_QUEUED);
		abs_episode_row_t expected;
		episode_row(&expected, ids[n++], true);
		assert(!strcmp(j->episode_id, expected.episode_id) && !strcmp(j->item_id, expected.show_id));
	}
	assert(n == count);
	abs_download_snapshot_release(&snap);
}

// Seed a transfer result on the closed, disposable test card. Reopen through
// production queue recovery so the retention checks see the durable state.
static void transfer_result(const abs_download_config_t *cfg, const char *state) {
	abs_download_quiesce_storage();
	char path[1024];
	snprintf(path, sizeof(path), "%s/.local/audiobookshelf-downloads.db", cfg->sd_root);
	sqlite3 *db;
	assert(sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK);
	sqlite3_stmt *stmt;
	assert(sqlite3_prepare_v2(db, "UPDATE DOWNLOAD_JOB SET state=?,ack_reset_done=1,index_pending=0 "
		"WHERE id=(SELECT max(id) FROM DOWNLOAD_JOB)", -1, &stmt, NULL) == SQLITE_OK);
	assert(sqlite3_bind_text(stmt, 1, state, -1, SQLITE_STATIC) == SQLITE_OK);
	assert(sqlite3_step(stmt) == SQLITE_DONE && sqlite3_changes(db) == 1);
	sqlite3_finalize(stmt);
	sqlite3_close(db);
	assert(abs_download_init(cfg));
}

// Simulate the count-only schema on a separate disposable card.
static int test_auto_upgrade(const abs_download_config_t *cfg, const abs_auth_snapshot_t *auth) {
	char path[1024];
	snprintf(path, sizeof(path), "%s/.local/audiobookshelf-downloads.db", cfg->sd_root);
	sqlite3 *db;
	assert(sqlite3_open(path, &db) == SQLITE_OK);
	assert(sqlite3_exec(db, "PRAGMA user_version=2;"
		"CREATE TABLE PODCAST_RULE(id INTEGER PRIMARY KEY,profile TEXT,server TEXT,owner TEXT,library TEXT,"
		"keep INTEGER NOT NULL,UNIQUE(profile,server,owner,library));"
		"INSERT INTO PODCAST_RULE VALUES(1,'profile','http://example.test','owner','off',0),"
		"(2,'profile','http://example.test','owner','custom',20)", NULL, NULL, NULL) == SQLITE_OK);
	assert(sqlite3_close(db) == SQLITE_OK);
	for (int pass = 0; pass < 2; pass++) {
		assert(abs_download_init(cfg));
		unsigned card = abs_download_card_generation();
		abs_auto_rule_t rule;
		assert(abs_auto_scope(&rule, auth, "owner", "off", card) && rule.id == 1 && !rule.keep && rule.remove_played);
		assert(abs_auto_scope(&rule, auth, "owner", "custom", card) && rule.id == 2 && rule.keep == 20);
		assert(rule.remove_played == (pass == 0));
		if (!pass) assert(abs_auto_apply(&rule, ABS_AUTO_KEEP_PLAYED));
		abs_download_quiesce_storage();
	}
	puts("Auto-download upgrade preserved Off, a custom count and the saved removal choice");
	return 0;
}

static int test_auto(const abs_download_config_t *cfg, const abs_auth_snapshot_t *auth) {
	abs_auto_rule_t rule, other;
	unsigned card = abs_download_card_generation();
	assert(abs_auto_scope(&rule, auth, "owner", "library", card));
	assert(rule.keep == 5 && rule.remove_played && !rule.id);
	assert(!abs_auto_set(&rule, -1) && !abs_auto_set(&rule, 51));
	abs_auto_poll(auth, true);
	assert(!latest_calls);
	assert(abs_auto_refresh(&rule, auth, NULL, NULL, 0, false) && rule.id);
	assert(abs_auto_scope(&other, auth, "another", "library", card) && !other.id && other.keep == 5);
	assert(abs_auto_scope(&other, auth, "owner", "elsewhere", card) && !other.id && other.remove_played);
	abs_auto_rule_t stale = other;
	assert(abs_auto_apply(&other, ABS_AUTO_OFF));
	assert(!abs_auto_plan(&stale, NULL, 0, NULL));
	assert(abs_auto_scope(&other, auth, "owner", "elsewhere", card) && !other.keep);
	abs_download_quiesce_storage();
	assert(abs_download_init(cfg));
	assert(!abs_auto_set(&rule, 1));
	card = abs_download_card_generation();
	assert(abs_auto_scope(&rule, auth, "owner", "library", card) && rule.keep == 5 && rule.remove_played);
	abs_auto_poll(auth, true);
	abs_auto_poll(auth, false);
	assert(latest_calls == 2);
	// The pending local finish and existing file use their own positions.
	queued_ids((int[]){0, 3, 4}, 3);
	abs_episode_row_t pair[2];
	episode_row(&pair[0], 900, true); episode_row(&pair[1], 899, true);
	assert(abs_episode_preload(auth, "owner", "library", card, pair, NULL));
	queued_ids((int[]){0, 3, 4}, 3);
	assert(abs_auto_set(&rule, 50));
	fail_second_page = true;
	assert(!abs_auto_refresh(&rule, auth, NULL, NULL, 0, false));
	queued_ids((int[]){0, 3, 4}, 3);
	fail_second_page = false;
	assert(abs_auto_refresh(&rule, auth, NULL, NULL, 0, false));
	int ids[48] = {0};
	for (int i = 1; i < 48; i++) ids[i] = i + 2;
	queued_ids(ids, 48);

	// A manual request takes over a pending auto job and survives rotation.
	abs_download_enqueue_t req = {.profile_id = auth->profile_id, .server = auth->server, .owner_id = "owner",
		.library_id = "library", .destination = "", .item_id = "show", .episode_id = "episode-4", .title = "Manual"};
	char error[ABS_DL_ERROR_MAX];
	bool deduped;
	assert(abs_download_enqueue_episode(&req, NULL, &deduped, error, sizeof(error)) && deduped);
	assert(abs_auto_set(&rule, 1));
	first_episode = 100;
	assert(abs_episode_preload(auth, "owner", "library", card, pair, NULL));
	queued_ids((int[]){4, 100}, 2);
	assert(abs_auto_apply(&rule, ABS_AUTO_KEEP_PLAYED));
	assert(abs_auto_apply(&rule, ABS_AUTO_OFF));
	abs_download_quiesce_storage();
	assert(abs_download_init(cfg));
	card = abs_download_card_generation();
	assert(abs_auto_scope(&rule, auth, "owner", "library", card) && !rule.keep && !rule.remove_played);
	queued_ids((int[]){4}, 1);
	int requests = latest_calls;
	abs_auto_poll(auth, true);
	assert(latest_calls == requests);
	assert(abs_auto_set(&rule, 1));
	abs_auto_poll(auth, true);
	assert(abs_download_clear_podcast_queue());
	abs_auto_poll(auth, true);
	queued_ids(NULL, 0);
	first_episode = 101;
	abs_auto_poll(auth, true);
	queued_ids((int[]){101}, 1);
	transfer_result(cfg, "DONE");
	saved_first = true;
	first_episode = 102;
	abs_auto_poll(auth, true);
	assert(!removed);
	transfer_result(cfg, "FAILED");
	abs_auto_poll(auth, true);
	assert(!removed);
	transfer_result(cfg, "DONE");
	replacement_ready = true;
	started = true;
	abs_auto_poll(auth, true);
	assert(!removed);
	started = false;
	playing = true;
	abs_auto_poll(auth, true);
	assert(!removed);
	playing = false;
	heard = true;
	abs_auto_poll(auth, true); // Even a full replacement window must respect Keep played.
	assert(!removed);
	card = abs_download_card_generation();
	abs_episode_manifest_t id = {.server = "http://example.test", .owner = "owner", .show = "another-show", .episode = "episode-101"};
	assert(!abs_auto_remove_played(&id, card));
	assert(abs_auto_scope(&rule, auth, "owner", "library", card) && rule.keep == 1 && !rule.remove_played);
	assert(abs_auto_apply(&rule, ABS_AUTO_REMOVE_PLAYED) && rule.keep == 1);
	assert(!abs_auto_remove_played(&id, card - 1));
	strcpy(id.owner, "different");
	assert(!abs_auto_remove_played(&id, card));
	strcpy(id.owner, "owner");
	playing = true;
	assert(!abs_auto_remove_played(&id, card));
	playing = false;
	assert(abs_auto_remove_played(&id, card) && removed);
	abs_download_quiesce_storage();
	puts("Auto-download: scope, restart, polling, two pages, oldest-first playback, manual takeover and cancellation passed");
	return 0;
}
