#ifndef ABS_EPISODE_BULK_H
#define ABS_EPISODE_BULK_H

#include "audiobookshelf.h"

// A blank show queues from Latest Episodes across the library. On failure or
// cancellation, queued still reports how many new jobs were saved.
bool abs_episode_queue_unfinished(const abs_auth_snapshot_t *auth, const char *owner,
	const char *library, const char *show, http_op_t *op, int *queued);

// With automatic downloads off, Play next retains the chosen pair as before.
bool abs_episode_preload(const abs_auth_snapshot_t *auth, const char *owner, const char *library,
	unsigned card, const abs_episode_row_t pair[2], http_op_t *op);

#endif
