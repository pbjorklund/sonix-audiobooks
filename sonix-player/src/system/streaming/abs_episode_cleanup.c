#include "abs_episode_cleanup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "abs_episode_playback.h"
#include "src/system/library/audiobookdb.h"
#include "src/system/playback/device_state.h"

static int by_show(const void *a, const void *b) {
	const abs_episode_download_id_t *left = a, *right = b;
	return strcmp(left->show, right->show);
}

static int by_episode(const void *a, const void *b) {
	const abs_episode_row_t *left = a, *right = b;
	return strcmp(left->episode_id, right->episode_id);
}

static int episode_key(const void *key, const void *entry) {
	const abs_episode_row_t *row = entry;
	return strcmp(key, row->episode_id);
}

// ABS's item middleware sends plain "Not Found" for a missing ID and 403
// for a library item the account cannot access. Do not treat an HTML error,
// a redirected error or a truncated body as permission to erase a download.
static bool show_deleted(const abs_auth_snapshot_t *auth, const char *show, http_op_t *op) {
	char encoded[ABS_ID_MAX * 3], url[ABS_URL_MAX], header[ABS_TOKEN_MAX + 32];
	http_url_encode(show, encoded, sizeof(encoded));
	if ((size_t)snprintf(url, sizeof(url), "%s/api/items/%s?expanded=1", auth->server, encoded) >= sizeof(url)) return false;
	snprintf(header, sizeof(header), "Authorization: Bearer %s\r\n", auth->token);
	http_req_t req = {.extra_headers = header, .same_origin_only = true, .want_error_body = true, .op = op};
	char *body = NULL;
	size_t len = 0;
	int status = 0;
	bool gone = http_request(url, &req, &body, &len, 64, 10, &status) && status == 404 &&
		!http_last_truncated() && !strcmp(http_last_final_url(), url) && body && len == 9 && !memcmp(body, "Not Found", len);
	free(body);
	memset(header, 0, sizeof(header));
	return gone;
}

static bool current_card(const abs_episode_removal_t *inventory, http_op_t *op) {
	return !http_op_cancelled(op) && inventory->generation == abs_download_card_generation();
}

static bool remove_unless_playing(const abs_episode_removal_t *inventory, const abs_episode_download_id_t *id, http_op_t *op) {
	device_state_t state;
	char local[SONIX_LINKED_PATH_MAX];
	device_state_get(&state);
	const char *in_use = abs_episode_playback_local_in_use(state.current_file, local, sizeof(local)) ? local : state.current_file;
	return current_card(inventory, op) &&
		abs_episode_download_remove(inventory->server, inventory->owner, id->show, id->episode, in_use);
}

static bool remove_played(const abs_episode_manifest_t *id, unsigned generation) {
	device_state_t state;
	char local[SONIX_LINKED_PATH_MAX];
	device_state_get(&state);
	const char *in_use = state.status == AUDIO_STATUS_STOPPED ? NULL :
		abs_episode_playback_local_in_use(state.current_file, local, sizeof(local)) ? local : state.current_file;
	abs_episode_checkpoint_t checkpoint;
	return !abs_episode_playback_active(id) && audiobookdb_episode_get(id, &checkpoint, NULL) && checkpoint.finished &&
		generation && generation == abs_download_card_generation() &&
		abs_episode_download_remove(id->server, id->owner, id->show, id->episode, in_use);
}

bool abs_episode_cleanup_played(const abs_episode_manifest_t *id) {
	return remove_played(id, abs_download_card_generation());
}

bool abs_episode_cleanup_synced(const char *server, const char *owner, const char *show, const char *episode,
	long long updated_ms, unsigned card_generation, http_op_t *op) {
	if (updated_ms <= 0 || !card_generation || card_generation != abs_download_card_generation() || http_op_cancelled(op)) return false;
	abs_episode_manifest_t id;
	char audio[SONIX_LINKED_PATH_MAX];
	if (!abs_episode_download_path(server, owner, show, episode, &id, audio, sizeof(audio)) || abs_episode_playback_active(&id)) return false;
	abs_episode_checkpoint_t base = {.identity = id};
	unsigned generation;
	bool exists = audiobookdb_episode_get(&id, &base, &generation);
	// A locally finished checkpoint can stay pending for upload.
	if (exists && base.dirty) return base.finished && !http_op_cancelled(op) && remove_played(&id, card_generation);
	if (exists && (base.updated_ms > updated_ms || (base.updated_ms == updated_ms && !base.finished))) return false;
	if (!exists || !base.finished || base.updated_ms != updated_ms) {
		abs_episode_checkpoint_t next = base;
		next.seconds = next.duration = id.duration;
		next.finished = true;
		next.updated_ms = updated_ms;
		if (http_op_cancelled(op) || card_generation != abs_download_card_generation() ||
			!audiobookdb_episode_apply(generation, &base, &next)) return false;
	}
	return !http_op_cancelled(op) && remove_played(&id, card_generation);
}

int abs_episode_cleanup_deleted(const abs_auth_snapshot_t *auth, const char *owner, http_op_t *op) {
	if (!auth || !auth->token[0] || !owner || !owner[0] || http_op_cancelled(op)) return 0;
	abs_episode_removal_t inventory = {0};
	snprintf(inventory.server, sizeof(inventory.server), "%s", auth->server);
	if ((size_t)snprintf(inventory.owner, sizeof(inventory.owner), "%s", owner) >= sizeof(inventory.owner) ||
		!abs_episode_download_inventory(&inventory, NULL)) return 0;
	if (inventory.count > 1) qsort(inventory.episodes, (size_t)inventory.count, sizeof(*inventory.episodes), by_show);
	int removed = 0;
	for (int first = 0; first < inventory.count && current_card(&inventory, op);) {
		const char *show = inventory.episodes[first].show;
		int end = first + 1;
		while (end < inventory.count && !strcmp(show, inventory.episodes[end].show)) end++;
		abs_episode_row_t *remote = NULL;
		int status = 0;
		int count = audiobookshelf_show_episodes(auth, show, op, &remote, &status);
		bool authoritative = count >= 0;
		if (count > 1) {
			qsort(remote, (size_t)count, sizeof(*remote), by_episode);
			for (int i = 1; i < count && authoritative; i++) authoritative = by_episode(&remote[i - 1], &remote[i]) != 0;
		}
		bool show_gone = count < 0 && status == 404 && current_card(&inventory, op) && show_deleted(auth, show, op);
		if (authoritative || show_gone) {
			for (int i = first; i < end && current_card(&inventory, op); i++) {
				const abs_episode_download_id_t *id = &inventory.episodes[i];
				if (count > 0 && bsearch(id->episode, remote, (size_t)count, sizeof(*remote), episode_key)) continue;
				if (remove_unless_playing(&inventory, id, op)) removed++;
			}
		}
		free(remote);
		first = end;
	}
	free(inventory.episodes);
	return removed;
}
