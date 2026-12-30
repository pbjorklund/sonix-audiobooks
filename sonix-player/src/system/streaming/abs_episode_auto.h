#ifndef ABS_EPISODE_AUTO_H
#define ABS_EPISODE_AUTO_H

#include "abs_episode_card.h"

#define ABS_AUTO_DEFAULT_KEEP 5
// Positive choices set the count. Zero is a library refresh without an edit.
enum { ABS_AUTO_OFF = -1, ABS_AUTO_KEEP_PLAYED = -2, ABS_AUTO_REMOVE_PLAYED = -3 };

// A rule belongs to one verified account, library and physical queue generation.
typedef struct {
	char profile[ABS_PROFILE_ID_MAX], server[ABS_SERVER_MAX], owner[ABS_ID_MAX], library[ABS_ID_MAX];
	unsigned card;
	long long id;
	int keep;
	bool remove_played;
} abs_auto_rule_t;

bool abs_auto_get(abs_auto_rule_t *rule);
bool abs_auto_set(abs_auto_rule_t *rule, int keep);
bool abs_auto_apply(abs_auto_rule_t *rule, int choice);
bool abs_auto_next(const abs_auth_snapshot_t *auth, long long after, abs_auto_rule_t *rule);
bool abs_auto_plan(abs_auto_rule_t *rule, const abs_episode_row_t *rows, int count, bool *enqueue);
bool abs_auto_expired(const abs_auto_rule_t *rule, long long after, abs_episode_row_t *row, long long *job, bool *replace);
bool abs_auto_owned_played(const abs_episode_manifest_t *id, unsigned card);
bool abs_auto_remove_played(const abs_episode_manifest_t *id, unsigned card);
void abs_auto_forget(const abs_auto_rule_t *rule, long long job);

bool abs_auto_scope(abs_auto_rule_t *rule, const abs_auth_snapshot_t *auth, const char *owner, const char *library, unsigned card);
bool abs_auto_refresh(abs_auto_rule_t *rule, const abs_auth_snapshot_t *auth, http_op_t *op,
	const abs_episode_row_t *first_page, int count, bool more);
void abs_auto_poll(const abs_auth_snapshot_t *auth, bool reconnect);
void abs_auto_completed(const abs_download_job_t *job);

#endif
