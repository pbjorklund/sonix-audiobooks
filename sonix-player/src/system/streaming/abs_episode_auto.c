#include "abs_episode_auto.h"
#include "abs_episode_playback.h"
#include "src/system/audio/audio.h"
#include "src/system/library/audiobookdb.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// A reconnect and a foreground browse can discover the same release. Only one
// window may rotate files at a time; the transfer worker never waits on HTTP.
static pthread_mutex_t rotation = PTHREAD_MUTEX_INITIALIZER;

bool abs_auto_scope(abs_auto_rule_t *r, const abs_auth_snapshot_t *auth, const char *owner, const char *library, unsigned card) {
	*r = (abs_auto_rule_t){.card = card};
	if (!owner || !library || strlen(owner) >= sizeof(r->owner) || strlen(library) >= sizeof(r->library)) return false;
	strcpy(r->profile, auth->profile_id); strcpy(r->server, auth->server);
	strcpy(r->owner, owner); strcpy(r->library, library);
	return abs_auto_get(r);
}

bool abs_auto_apply(abs_auto_rule_t *rule, int choice) {
	if (choice == 0) return true;
	if (choice == ABS_AUTO_KEEP_PLAYED || choice == ABS_AUTO_REMOVE_PLAYED) {
		rule->remove_played = choice == ABS_AUTO_REMOVE_PLAYED;
		return abs_auto_set(rule, rule->keep);
	}
	return abs_auto_set(rule, choice == ABS_AUTO_OFF ? 0 : choice);
}

static bool remove_idle(const abs_episode_manifest_t *id, unsigned card) {
	char playing[SONIX_LINKED_PATH_MAX] = "";
	if (audio_get_status() != AUDIO_STATUS_STOPPED) audio_get_current_file(playing, sizeof(playing));
	return card == abs_download_card_generation() && !abs_episode_playback_active(id) &&
		abs_episode_download_remove(id->server, id->owner, id->show, id->episode, playing);
}

bool abs_auto_remove_played(const abs_episode_manifest_t *id, unsigned card) {
	abs_episode_checkpoint_t cp;
	return abs_auto_owned_played(id, card) && audiobookdb_episode_get(id, &cp, NULL) && cp.finished && remove_idle(id, card);
}

static void rotate(const abs_auto_rule_t *r, http_op_t *op) {
	long long job = 0;
	abs_episode_row_t row;
	bool replace;
	while (!http_op_cancelled(op) && abs_auto_expired(r, job, &row, &job, &replace)) {
		abs_episode_manifest_t id;
		char audio[SONIX_LINKED_PATH_MAX];
		if (!abs_episode_download_path(r->server, r->owner, row.show_id, row.episode_id, &id, audio, sizeof(audio))) {
			abs_auto_forget(r, job);
			continue;
		}
		abs_episode_checkpoint_t checkpoint;
		bool known = audiobookdb_episode_get(&id, &checkpoint, NULL);
		if (known && checkpoint.finished) {
			if (!r->remove_played) continue;
		} else if (!replace || (known && checkpoint.seconds > 0)) continue;
		if (!http_op_cancelled(op) && remove_idle(&id, r->card)) abs_auto_forget(r, job);
	}
}

void abs_auto_completed(const abs_download_job_t *job) {
	if (!job->library_id[0] || strlen(job->library_id) >= ABS_ID_MAX || strlen(job->owner_id) >= ABS_ID_MAX ||
		strlen(job->profile_id) >= ABS_PROFILE_ID_MAX || pthread_mutex_trylock(&rotation)) return;
	abs_auto_rule_t r = {.card = abs_download_card_generation()};
	strcpy(r.server, job->server); strcpy(r.profile, job->profile_id);
	strcpy(r.owner, job->owner_id); strcpy(r.library, job->library_id);
	if (abs_auto_get(&r) && r.keep) rotate(&r, NULL);
	pthread_mutex_unlock(&rotation);
}

static bool collect(const abs_auto_rule_t *r, const abs_auth_snapshot_t *auth, http_op_t *op,
	const abs_episode_row_t *first, int count, bool more, abs_episode_row_t *rows, int *used) {
	int cap = first || r->keep > ABS_PAGE_LIMIT ? ABS_PAGE_LIMIT : r->keep;
	abs_episode_row_t *page = calloc(cap, sizeof(*page));
	if (!page) return false;
	bool ok = true;
	for (int p = 0; ok && p * cap < r->keep; p++) {
		if (http_op_cancelled(op) || r->card != abs_download_card_generation()) { ok = false; break; }
		const abs_episode_row_t *source = p == 0 ? first : NULL;
		if (!source) {
			count = audiobookshelf_latest_episodes(auth, r->library, p, page, cap, &more, op);
			source = page;
		}
		if (count < 0 || count > cap) { ok = false; break; }
		for (int i = 0; i < count && p * cap + i < r->keep; i++) {
			const abs_episode_row_t *row = &source[i];
			if (row->latest_position > r->keep || row->finished) continue;
			if (!row->show_id[0] || !row->episode_id[0]) { ok = false; break; }
			for (int j = 0; j < *used; j++) {
				if (!strcmp(rows[j].show_id, row->show_id) && !strcmp(rows[j].episode_id, row->episode_id)) ok = false;
			}
			if (!ok) break;
			abs_episode_manifest_t id = {0};
			strcpy(id.server, r->server); strcpy(id.owner, r->owner);
			strcpy(id.show, row->show_id); strcpy(id.episode, row->episode_id);
			abs_episode_checkpoint_t cp;
			if (audiobookdb_episode_get(&id, &cp, NULL) && cp.dirty && cp.finished) continue;
			char path[SONIX_LINKED_PATH_MAX];
			rows[*used] = *row;
			rows[(*used)++].downloaded = abs_episode_download_path(r->server, r->owner, id.show, id.episode, NULL, path, sizeof(path));
		}
		if (!more) break;
	}
	free(page);
	return ok;
}

bool abs_auto_refresh(abs_auto_rule_t *r, const abs_auth_snapshot_t *auth, http_op_t *op,
	const abs_episode_row_t *first_page, int count, bool more) {
	if (!r->keep) return true;
	if (r->keep < 0 || r->keep > ABS_LATEST_EPISODE_LIMIT || strcmp(auth->profile_id, r->profile) ||
		strcmp(auth->server, r->server)) return false;
	pthread_mutex_lock(&rotation);
	abs_episode_row_t *rows = calloc(r->keep, sizeof(*rows));
	bool enqueue[ABS_LATEST_EPISODE_LIMIT];
	int n = 0;
	bool ok = rows && collect(r, auth, op, first_page, count, more, rows, &n) && !http_op_cancelled(op) &&
		abs_auto_plan(r, rows, n, enqueue);
	for (int i = 0; ok && i < n; i++) {
		if (!enqueue[i]) continue;
		abs_download_enqueue_t req = {.profile_id = r->profile, .server = r->server, .owner_id = r->owner,
			.library_id = r->library, .destination = "", .item_id = rows[i].show_id, .episode_id = rows[i].episode_id,
			.title = rows[i].title[0] ? rows[i].title : rows[i].episode_id, .remote_progress = -1,
			.auto_rule = r->id, .auto_card = r->card};
		char error[ABS_DL_ERROR_MAX];
		ok = !http_op_cancelled(op) && abs_download_enqueue_episode(&req, NULL, NULL, error, sizeof(error));
	}
	if (ok) rotate(r, op);
	free(rows);
	pthread_mutex_unlock(&rotation);
	return ok;
}

// Recheck libraries discovered by a verified browse using the existing online worker.
void abs_auto_poll(const abs_auth_snapshot_t *auth, bool reconnect) {
	static struct { char profile[ABS_PROFILE_ID_MAX]; unsigned card; time_t due; } checks[ABS_PROFILE_MAX];
	struct timespec now;
	if (clock_gettime(CLOCK_MONOTONIC, &now)) return;
	int slot = 0;
	for (int i = 0; i < ABS_PROFILE_MAX; i++) {
		if (!strcmp(checks[i].profile, auth->profile_id)) { slot = i; break; }
		if (checks[i].due < checks[slot].due) slot = i;
	}
	unsigned card = abs_download_card_generation();
	if (!reconnect && checks[slot].card == card && !strcmp(checks[slot].profile, auth->profile_id) && now.tv_sec < checks[slot].due) return;
	strcpy(checks[slot].profile, auth->profile_id);
	checks[slot].card = card;
	checks[slot].due = now.tv_sec + 900;
	abs_auto_rule_t r;
	if (!abs_auto_next(auth, 0, &r)) return;
	abs_progress_page_t progress = {0};
	char owner[ABS_ID_MAX];
	if (audiobookshelf_episode_progress(auth, NULL, owner, &progress) && card == r.card &&
		audiobookshelf_episode_badges(auth, owner, NULL, 0, NULL, &progress, card)) {
		do {
			if (!strcmp(owner, r.owner) && !abs_auto_refresh(&r, auth, NULL, NULL, 0, false)) break;
		} while (abs_auto_next(auth, r.id, &r) && r.card == card);
	}
	audiobookshelf_progress_free(&progress);
}
