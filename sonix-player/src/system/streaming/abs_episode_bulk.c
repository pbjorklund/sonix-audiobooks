#include "abs_episode_bulk.h"
#include "abs_episode_auto.h"

#include <stdlib.h>
#include <string.h>

#include "src/system/library/audiobookdb.h"

static bool queue_rows(const abs_auth_snapshot_t *auth, const char *owner, const char *library,
	const abs_episode_row_t *rows, int count, bool latest, http_op_t *op, unsigned card, int *queued) {
	for (int i = 0; i < count; i++) {
		if (http_op_cancelled(op) || card != abs_download_card_generation()) return false;
		const abs_episode_row_t *row = &rows[i];
		if (row->finished) continue;
		if (latest) {
			// Recent episodes already excludes server-finished entries. A pending
			// finish on this player can be newer than the server's view.
			abs_episode_manifest_t id = {0};
			strcpy(id.server, auth->server);
			strcpy(id.owner, owner);
			strcpy(id.show, row->show_id);
			strcpy(id.episode, row->episode_id);
			abs_episode_checkpoint_t checkpoint;
			if (audiobookdb_episode_get(&id, &checkpoint, NULL) && checkpoint.dirty && checkpoint.finished) continue;
		}
		char path[SONIX_LINKED_PATH_MAX];
		if (abs_episode_download_path(auth->server, owner, row->show_id, row->episode_id, NULL, path, sizeof(path))) continue;
		if (http_op_cancelled(op) || card != abs_download_card_generation()) return false;
		abs_download_enqueue_t req = {.profile_id = auth->profile_id, .server = auth->server,
			.owner_id = owner, .library_id = library, .destination = "", .item_id = row->show_id,
			.episode_id = row->episode_id, .title = row->title[0] ? row->title : row->episode_id, .remote_progress = -1};
		char error[ABS_DL_ERROR_MAX];
		bool deduped;
		if (!abs_download_enqueue_episode(&req, NULL, &deduped, error, sizeof(error))) return false;
		if (!deduped) ++*queued;
	}
	return true;
}

bool abs_episode_preload(const abs_auth_snapshot_t *auth, const char *owner, const char *library,
	unsigned card, const abs_episode_row_t pair[2], http_op_t *op) {
	abs_auto_rule_t rule;
	if (!abs_auto_scope(&rule, auth, owner, library, card)) return false;
	if (rule.keep) return abs_auto_refresh(&rule, auth, op, NULL, 0, false);
	if (!pair[0].episode_id[0]) return true;
	int queued = 0, count = pair[1].episode_id[0] ? 2 : 1;
	return queue_rows(auth, owner, library, pair, count, false, op, card, &queued);
}

bool abs_episode_queue_unfinished(const abs_auth_snapshot_t *auth, const char *owner,
	const char *library, const char *show, http_op_t *op, int *queued) {
	*queued = 0;
	unsigned card = abs_download_card_generation();
	if (show[0]) {
		abs_episode_row_t *rows = NULL;
		int count = audiobookshelf_show_episodes(auth, show, op, &rows, NULL);
		abs_progress_page_t progress = {0};
		char verified[ABS_ID_MAX];
		bool ok = count == 0 || (count > 0 && audiobookshelf_episode_progress(auth, op, verified, &progress) &&
			!strcmp(owner, verified) && audiobookshelf_episode_badges(auth, owner, rows, count, op, &progress, 0) &&
			queue_rows(auth, owner, library, rows, count, false, op, card, queued));
		audiobookshelf_progress_free(&progress);
		free(rows);
		return ok;
	}

	abs_episode_row_t *rows = calloc(ABS_PAGE_LIMIT, sizeof(*rows));
	if (!rows) return false;
	bool ok = false, more;
	for (int page = 0; !http_op_cancelled(op) && card == abs_download_card_generation(); page++) {
		int count = audiobookshelf_latest_episodes(auth, library, page, rows, ABS_PAGE_LIMIT, &more, op);
		int take = abs_latest_page_size(page, ABS_PAGE_LIMIT);
		if (count > take) count = take;
		if (count < 0 || !queue_rows(auth, owner, library, rows, count, true, op, card, queued)) break;
		if (!more || !abs_latest_page_size(page + 1, ABS_PAGE_LIMIT)) { ok = true; break; }
	}
	free(rows);
	return ok;
}
