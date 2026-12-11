#ifndef ABS_EPISODE_CLEANUP_H
#define ABS_EPISODE_CLEANUP_H

#include "abs_episode_card.h"

// Call after a successful online catalogue refresh and owner verification.
// Only retained downloads in this server/account namespace are candidates.
int abs_episode_cleanup_deleted(const abs_auth_snapshot_t *auth, const char *owner, http_op_t *op);

// Use only after natural playback completion or a verified account snapshot.
bool abs_episode_cleanup_played(const abs_episode_manifest_t *id);
bool abs_episode_cleanup_synced(const char *server, const char *owner, const char *show, const char *episode,
	long long updated_ms, unsigned card_generation, http_op_t *op);

#endif
