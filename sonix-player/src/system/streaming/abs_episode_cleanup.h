#ifndef ABS_EPISODE_CLEANUP_H
#define ABS_EPISODE_CLEANUP_H

#include "abs_episode_card.h"

// Call after a successful online catalogue refresh and owner verification.
// Only retained downloads in this server/account namespace are candidates.
int abs_episode_cleanup_deleted(const abs_auth_snapshot_t *auth, const char *owner, http_op_t *op);

#endif
