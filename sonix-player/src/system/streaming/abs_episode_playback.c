#include "abs_episode_playback.h"
#include "abs_episode_auto.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "src/system/library/audiobookdb.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char source[SONIX_LINKED_PATH_MAX];
static char local_source[SONIX_LINKED_PATH_MAX];
static abs_episode_manifest_t identity;
static bool active;
static unsigned generation;
static double saved = -1.;
static bool saved_finished;
static long long saved_mono;

static long long clock_ms(clockid_t clock) {
	struct timespec ts;
	if (clock_gettime(clock, &ts) != 0) return 0;
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool equal_id(const abs_episode_manifest_t *a, const abs_episode_manifest_t *b) {
	return !strcmp(a->server, b->server) && !strcmp(a->owner, b->owner) &&
		!strcmp(a->show, b->show) && !strcmp(a->episode, b->episode);
}

bool abs_episode_playback_identity(const char *path, abs_episode_manifest_t *out) {
	if (!path || !path[0] || !out) return false;
	pthread_mutex_lock(&lock);
	bool ok = source[0] && !strcmp(source, path) && generation == audiobookdb_history_generation();
	if (ok) *out = identity;
	pthread_mutex_unlock(&lock);
	return ok || abs_episode_card_identity(path, out);
}

void abs_episode_playback_register(const char *path, const abs_episode_manifest_t *id) {
	pthread_mutex_lock(&lock);
	if (path && id && strlen(path) < sizeof(source)) {
		strcpy(source, path);
		local_source[0] = '\0';
		identity = *id;
		generation = audiobookdb_history_generation();
		saved = -1.;
		saved_finished = false;
		saved_mono = 0;
		active = true;
	} else {
		active = false;
		local_source[0] = '\0';
	}
	pthread_mutex_unlock(&lock);
}

bool abs_episode_playback_active(const abs_episode_manifest_t *id) {
	pthread_mutex_lock(&lock);
	bool yes = active && generation == audiobookdb_history_generation() && equal_id(id, &identity);
	pthread_mutex_unlock(&lock);
	return yes;
}

void abs_episode_playback_deactivate(void) {
	pthread_mutex_lock(&lock);
	active = false;
	pthread_mutex_unlock(&lock);
}

bool abs_episode_playback_local(const char *source_path, char *local, size_t cap) {
	abs_episode_manifest_t from, to;
	if (!source_path || !local || !cap) return false;
	local[0] = '\0';
	pthread_mutex_lock(&lock);
	bool ok = !strcmp(source, source_path) && generation == audiobookdb_history_generation();
	if (ok) from = identity;
	pthread_mutex_unlock(&lock);
	if (!ok || !from.audio[0] || !abs_episode_download_path(from.server, from.owner, from.show, from.episode,
		&to, local, cap)) return false;
	if (strcmp(from.file, to.file) || strcmp(from.audio, to.audio) || (from.bytes > 0 && from.bytes != to.bytes)) {
		local[0] = '\0';
		return false;
	}
	return true;
}

void abs_episode_playback_did_switch(const char *source_path, const char *local) {
	pthread_mutex_lock(&lock);
	if (!strcmp(source, source_path) && generation == audiobookdb_history_generation())
		snprintf(local_source, sizeof(local_source), "%s", local);
	pthread_mutex_unlock(&lock);
}

bool abs_episode_playback_switched(const char *source_path) {
	pthread_mutex_lock(&lock);
	bool yes = local_source[0] && !strcmp(source, source_path) && generation == audiobookdb_history_generation();
	pthread_mutex_unlock(&lock);
	return yes;
}

bool abs_episode_playback_local_in_use(const char *source_path, char *local, size_t cap) {
	pthread_mutex_lock(&lock);
	bool yes = local_source[0] && !strcmp(source, source_path) && generation == audiobookdb_history_generation() &&
		strlen(local_source) < cap;
	if (yes) strcpy(local, local_source);
	pthread_mutex_unlock(&lock);
	return yes;
}

double abs_episode_playback_resume(const char *path) {
	abs_episode_manifest_t id;
	abs_episode_checkpoint_t s;
	if (!abs_episode_playback_identity(path, &id) || !audiobookdb_episode_get(&id, &s, NULL) || s.finished) return -1.;
	return id.duration > 0 && s.seconds >= id.duration ? -1. : s.seconds;
}

bool abs_episode_playback_note(const char *path, double seconds, double duration, bool force, bool finished) {
	if (!isfinite(seconds) || seconds < 0 || !isfinite(duration) || duration <= 0) return false;
	pthread_mutex_lock(&lock);
	if (!source[0] || strcmp(path, source) || generation != audiobookdb_history_generation()) {
		pthread_mutex_unlock(&lock);
		return false;
	}
	active = !force && !finished;
	if (!finished && saved_finished && seconds >= duration - .1) {
		pthread_mutex_unlock(&lock);
		return false;
	}
	if (finished) seconds = duration;
	if (seconds > duration) seconds = duration;
	long long now = clock_ms(CLOCK_MONOTONIC);
	if (!finished && ((!force && now - saved_mono < 5000) ||
		(saved >= 0 && !saved_finished && fabs(saved - seconds) < .03) || (saved < 0 && seconds == 0))) {
		pthread_mutex_unlock(&lock);
		return false;
	}
	abs_episode_checkpoint_t value = {.identity = identity, .seconds = seconds, .duration = duration,
		.updated_ms = clock_ms(CLOCK_REALTIME), .finished = finished, .dirty = true};
	unsigned epoch = generation;
	pthread_mutex_unlock(&lock);
	if (!audiobookdb_episode_save(epoch, &value)) return false;
	pthread_mutex_lock(&lock);
	if (generation == epoch && !strcmp(path, source)) {
		saved = seconds;
		saved_finished = finished;
		saved_mono = now;
	}
	pthread_mutex_unlock(&lock);
	if (force || finished) audiobookshelf_episode_progress_wake();
	return true;
}

// Only a committed, same-account finish can release an automatic download.
bool abs_episode_sync_download(const char *server, const char *owner, const char *show, const char *episode,
	bool finished, double seconds,
	long long updated_ms, unsigned card, http_op_t *op) {
	if (updated_ms <= 0 || !card || card != abs_download_card_generation() || http_op_cancelled(op)) return false;
	abs_episode_manifest_t id;
	char audio[SONIX_LINKED_PATH_MAX];
	if (!abs_episode_download_path(server, owner, show, episode, &id, audio, sizeof(audio)) ||
		abs_episode_playback_active(&id)) return false;
	abs_episode_checkpoint_t base = {.identity = id};
	unsigned epoch;
	if (audiobookdb_episode_get(&id, &base, &epoch) && (base.dirty || base.updated_ms >= updated_ms)) return false;
	abs_episode_checkpoint_t next = base;
	next.duration = id.duration;
	next.seconds = finished ? id.duration : seconds;
	next.finished = finished;
	next.updated_ms = updated_ms;
	if (http_op_cancelled(op) || card != abs_download_card_generation() || abs_episode_playback_active(&id) ||
		!audiobookdb_episode_apply(epoch, &base, &next)) return false;
	if (finished && !http_op_cancelled(op)) abs_auto_remove_played(&id, card);
	return true;
}

bool abs_episode_mark(const abs_episode_manifest_t *id, bool played) {
	unsigned epoch = audiobookdb_history_generation();
	abs_episode_checkpoint_t value = {.identity = *id, .seconds = played ? id->duration : 0,
		.duration = id->duration, .updated_ms = clock_ms(CLOCK_REALTIME), .finished = played, .dirty = true};
	if (!audiobookdb_episode_save(epoch, &value)) return false;
	audiobookshelf_episode_progress_wake();
	return true;
}
