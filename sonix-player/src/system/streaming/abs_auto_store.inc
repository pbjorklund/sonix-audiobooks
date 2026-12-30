// Part of abs_download.c: use the queue mutex, card guard and enqueue transaction.
// A positive job is owned by this rule. Zero reserves a slot until enqueue commits.
// -1 is an existing card copy. -2 suppresses retries after a manual request or
// cancellation without counting an absent file as a successful replacement.
static bool auto_schema_locked(void) {
	if (!db_exec(
		"CREATE TABLE IF NOT EXISTS PODCAST_RULE("
		"id INTEGER PRIMARY KEY,profile TEXT,server TEXT,owner TEXT,library TEXT,keep INTEGER NOT NULL,"
		"remove_played INTEGER NOT NULL DEFAULT 1,UNIQUE(profile,server,owner,library));"
		"CREATE TABLE IF NOT EXISTS PODCAST_SLOT("
		"rule INTEGER,show TEXT,episode TEXT,job INTEGER NOT NULL,wanted INTEGER NOT NULL,"
		"PRIMARY KEY(rule,show,episode));"
		"CREATE INDEX IF NOT EXISTS podcast_slot_job ON PODCAST_SLOT(job);"
		"CREATE TRIGGER IF NOT EXISTS podcast_slot_clear AFTER DELETE ON DOWNLOAD_JOB BEGIN "
		"UPDATE PODCAST_SLOT SET job=-2 WHERE job=OLD.id; END;")) return false;
	// Previous builds stored only the count. Preserve explicit Off and all custom counts.
	return sqlite3_table_column_metadata(db, "main", "PODCAST_RULE", "remove_played", NULL, NULL, NULL, NULL, NULL) == SQLITE_OK ||
		db_exec("ALTER TABLE PODCAST_RULE ADD COLUMN remove_played INTEGER NOT NULL DEFAULT 1");
}

static bool auto_ready_locked(const abs_auto_rule_t *r) {
	return r->card && r->card == card_generation && command_ready_locked(NULL, 0);
}

static sqlite3_stmt *auto_query(const char *sql, long long id) {
	sqlite3_stmt *s = prepare_locked(sql);
	if (s) sqlite3_bind_int64(s, 1, id);
	return s;
}

static bool auto_exec(sqlite3_stmt *s) {
	bool ok = s && sqlite3_step(s) == SQLITE_DONE;
	sqlite3_finalize(s);
	return ok;
}

static bool auto_read_locked(abs_auto_rule_t *r) {
	r->id = 0;
	r->keep = ABS_AUTO_DEFAULT_KEEP;
	r->remove_played = true;
	if (!auto_ready_locked(r) || !*r->profile || !*r->owner || !*r->library || !*r->server) return false;
	sqlite3_stmt *s = prepare_locked("SELECT id,keep,remove_played FROM PODCAST_RULE WHERE profile=? AND server=? AND owner=? AND library=?");
	if (!s) return false;
	bind_text_or_empty(s, 1, r->profile); bind_text_or_empty(s, 2, r->server);
	bind_text_or_empty(s, 3, r->owner); bind_text_or_empty(s, 4, r->library);
	int rc = sqlite3_step(s);
	if (rc == SQLITE_ROW) {
		r->id = sqlite3_column_int64(s, 0);
		r->keep = sqlite3_column_int(s, 1);
		r->remove_played = sqlite3_column_int(s, 2) == 1;
	}
	sqlite3_finalize(s);
	return rc == SQLITE_DONE || (rc == SQLITE_ROW && r->id > 0 && r->keep >= 0 && r->keep <= ABS_LATEST_EPISODE_LIMIT);
}

bool abs_auto_get(abs_auto_rule_t *r) {
	pthread_mutex_lock(&lock);
	bool ok = auto_read_locked(r);
	pthread_mutex_unlock(&lock);
	return ok;
}

bool abs_auto_next(const abs_auth_snapshot_t *auth, long long after, abs_auto_rule_t *r) {
	pthread_mutex_lock(&lock);
	sqlite3_stmt *s = command_ready_locked(NULL, 0) ? auto_query(
		"SELECT owner,library FROM PODCAST_RULE WHERE id>? AND profile=? AND server=? AND keep>0 ORDER BY id LIMIT 1", after) : NULL;
	bool ok = false;
	if (s) {
		bind_text_or_empty(s, 2, auth->profile_id); bind_text_or_empty(s, 3, auth->server);
		if (sqlite3_step(s) == SQLITE_ROW && strlen(col_text(s, 0)) < ABS_ID_MAX && strlen(col_text(s, 1)) < ABS_ID_MAX) {
			r->card = card_generation;
			strcpy(r->server, auth->server); strcpy(r->profile, auth->profile_id);
			strcpy(r->owner, col_text(s, 0)); strcpy(r->library, col_text(s, 1));
			ok = auto_read_locked(r) && r->keep > 0;
		}
		sqlite3_finalize(s);
	}
	pthread_mutex_unlock(&lock);
	return ok;
}

static bool auto_bind_locked(const abs_download_enqueue_t *req, long long job, bool inserted) {
	if (!req->auto_rule) {
		// An explicit download takes precedence, including a deduped in-flight job.
		sqlite3_stmt *s = prepare_locked("UPDATE PODCAST_SLOT SET job=-2 WHERE show=? AND episode=? AND rule IN "
			"(SELECT id FROM PODCAST_RULE WHERE server=? AND owner=?)");
		if (!s) return false;
		bind_text_or_empty(s, 1, req->item_id); bind_text_or_empty(s, 2, req->episode_id);
		bind_text_or_empty(s, 3, req->server); bind_text_or_empty(s, 4, req->owner_id);
		return auto_exec(s);
	}
	if (req->auto_card != card_generation) return false;
	sqlite3_stmt *s = auto_query("UPDATE PODCAST_SLOT SET job=? WHERE rule=? AND show=? AND episode=? AND wanted=1 AND job=0",
		inserted ? job : -2);
	if (!s) return false;
	sqlite3_bind_int64(s, 2, req->auto_rule);
	bind_text_or_empty(s, 3, req->item_id); bind_text_or_empty(s, 4, req->episode_id);
	return auto_exec(s) && sqlite3_changes(db) == 1;
}

// Cancel obsolete transfers, never a manual one. Finalization owns its files
// until DONE. Stale completed jobs stay recorded until safe rotation.
static bool auto_stop_locked(long long rule) {
	sqlite3_stmt *s = auto_query("SELECT job FROM PODCAST_SLOT WHERE rule=? AND wanted=0 AND job>0", rule);
	if (!s) return false;
	int rc;
	bool ok = true;
	while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
		abs_download_job_t *j = job_by_id_locked(sqlite3_column_int64(s, 0));
		if (!j || j->state == ABS_DL_DONE || j->state == ABS_DL_CANCELLED || j->state == ABS_DL_FINALIZING) continue;
		if (j->id == active_id) ok = cancel_active_locked(j);
		else {
			bool paused = storage_paused;
			ok = cancel_inactive_locked(j);
			storage_paused = paused;
		}
		if (!ok) break;
	}
	sqlite3_finalize(s);
	return ok && rc == SQLITE_DONE && auto_exec(auto_query("DELETE FROM PODCAST_SLOT WHERE rule=? AND wanted=0 "
		"AND (job<=0 OR job IN (SELECT id FROM DOWNLOAD_JOB WHERE state='CANCELLED'))", rule));
}

// Never overwrite a choice made while the initial library fetch was in flight.
static bool auto_save_locked(abs_auto_rule_t *r, int keep, bool remove_played, bool initial) {
	if (!auto_ready_locked(r) || !*r->profile || !*r->owner || !*r->library || !*r->server) return false;
	const char *sql = initial ?
		"INSERT OR IGNORE INTO PODCAST_RULE(profile,server,owner,library,keep,remove_played) VALUES(?,?,?,?,?,?)" :
		"INSERT INTO PODCAST_RULE(profile,server,owner,library,keep,remove_played) VALUES(?,?,?,?,?,?) "
		"ON CONFLICT(profile,server,owner,library) DO UPDATE SET keep=excluded.keep,remove_played=excluded.remove_played";
	sqlite3_stmt *s = prepare_locked(sql);
	if (!s) return false;
	bind_text_or_empty(s, 1, r->profile); bind_text_or_empty(s, 2, r->server);
	bind_text_or_empty(s, 3, r->owner); bind_text_or_empty(s, 4, r->library);
	sqlite3_bind_int(s, 5, keep);
	sqlite3_bind_int(s, 6, remove_played);
	return auto_exec(s) && auto_read_locked(r) && r->id && r->keep == keep && r->remove_played == remove_played;
}

bool abs_auto_set(abs_auto_rule_t *r, int keep) {
	if (keep < 0 || keep > ABS_LATEST_EPISODE_LIMIT) return false;
	pthread_mutex_lock(&lock);
	bool ok = auto_ready_locked(r) && db_exec("BEGIN IMMEDIATE");
	if (ok) {
		ok = auto_save_locked(r, keep, r->remove_played, false) &&
			(keep || auto_exec(auto_query("UPDATE PODCAST_SLOT SET wanted=0 WHERE rule=?", r->id))) && db_exec("COMMIT");
		if (!ok) db_exec("ROLLBACK");
		else if (!keep) ok = auto_stop_locked(r->id);
	}
	pthread_mutex_unlock(&lock);
	return ok;
}

static bool auto_current_locked(const abs_auto_rule_t *r) {
	abs_auto_rule_t current = *r;
	return auto_read_locked(&current) && current.id == r->id && current.keep && current.keep == r->keep && current.remove_played == r->remove_played;
}

bool abs_auto_plan(abs_auto_rule_t *r, const abs_episode_row_t *rows, int n, bool *enqueue) {
	pthread_mutex_lock(&lock);
	bool ok = n >= 0 && n <= r->keep && (r->id ? auto_current_locked(r) :
		auto_save_locked(r, ABS_AUTO_DEFAULT_KEEP, true, true)) && db_exec("BEGIN IMMEDIATE");
	if (ok) {
		ok = auto_exec(auto_query("UPDATE PODCAST_SLOT SET wanted=0 WHERE rule=?", r->id));
		for (int i = 0; ok && i < n; i++) {
			sqlite3_stmt *s = auto_query("INSERT INTO PODCAST_SLOT(rule,show,episode,job,wanted) VALUES(?,?,?,?,1) "
				"ON CONFLICT(rule,show,episode) DO UPDATE SET wanted=1, job=CASE "
				"WHEN job<0 THEN CASE WHEN excluded.job=-1 THEN -1 ELSE -2 END "
				"WHEN job=0 THEN excluded.job "
				"WHEN excluded.job=0 AND EXISTS(SELECT 1 FROM DOWNLOAD_JOB WHERE id=job AND state='DONE') THEN -2 "
				"ELSE job END RETURNING job", r->id);
			if (!s) { ok = false; break; }
			bind_text_or_empty(s, 2, rows[i].show_id); bind_text_or_empty(s, 3, rows[i].episode_id);
			sqlite3_bind_int(s, 4, rows[i].downloaded ? -1 : 0);
			ok = sqlite3_step(s) == SQLITE_ROW;
			enqueue[i] = ok && !rows[i].downloaded && !sqlite3_column_int64(s, 0);
			ok = auto_exec(s) && ok;
		}
		if (!(ok = ok && db_exec("COMMIT"))) db_exec("ROLLBACK");
		else ok = auto_stop_locked(r->id);
	}
	pthread_mutex_unlock(&lock);
	return ok;
}

// Only the latest committed queue job for this exact library and episode can
// authorize removing a copy. Manual requests relinquish the slot's job ID.
#define AUTO_OWNED \
	" FROM PODCAST_SLOT a JOIN PODCAST_RULE r ON r.id=a.rule JOIN DOWNLOAD_JOB j ON a.job=j.id " \
	"WHERE a.job>0 AND j.state='DONE' AND j.index_pending=0 AND j.kind='podcastEpisode' " \
	"AND a.show=j.item_id AND a.episode=j.episode_id AND j.server=r.server AND j.owner_id=r.owner " \
	"AND j.library_id=r.library AND j.profile_id=r.profile AND NOT EXISTS(SELECT 1 FROM DOWNLOAD_JOB newer " \
	"WHERE newer.id>j.id AND newer.server=j.server AND newer.owner_id=j.owner_id " \
	"AND newer.item_id=j.item_id AND newer.episode_id=j.episode_id) "

bool abs_auto_owned_played(const abs_episode_manifest_t *id, unsigned card) {
	pthread_mutex_lock(&lock);
	sqlite3_stmt *s = card && card == card_generation && command_ready_locked(NULL, 0) ? prepare_locked(
		"SELECT 1" AUTO_OWNED "AND r.remove_played=1 AND r.server=? AND r.owner=? AND a.show=? AND a.episode=?") : NULL;
	if (s) {
		bind_text_or_empty(s, 1, id->server); bind_text_or_empty(s, 2, id->owner);
		bind_text_or_empty(s, 3, id->show); bind_text_or_empty(s, 4, id->episode);
	}
	bool found = s && sqlite3_step(s) == SQLITE_ROW;
	sqlite3_finalize(s);
	pthread_mutex_unlock(&lock);
	return found;
}

bool abs_auto_expired(const abs_auto_rule_t *r, long long after, abs_episode_row_t *row, long long *job, bool *replace) {
	pthread_mutex_lock(&lock);
	// Unfinished copies must wait for replacements. Played copies have their own policy.
	sqlite3_stmt *s = auto_current_locked(r) ? auto_query(
		"SELECT a.show,a.episode,a.job,(SELECT count(*) FROM PODCAST_SLOT b LEFT JOIN DOWNLOAD_JOB d ON d.id=b.job "
		"WHERE b.rule=?1 AND b.wanted=1 AND (b.job=-1 OR d.state='DONE'))=r.keep" AUTO_OWNED
		"AND a.rule=?1 AND a.wanted=0 AND a.job>?2 ORDER BY a.job LIMIT 1", r->id) : NULL;
	bool found = false;
	if (s) {
		sqlite3_bind_int64(s, 2, after);
		if (sqlite3_step(s) == SQLITE_ROW && strlen(col_text(s, 0)) < ABS_ID_MAX && strlen(col_text(s, 1)) < ABS_ID_MAX) {
			strcpy(row->show_id, col_text(s, 0)); strcpy(row->episode_id, col_text(s, 1));
			*job = sqlite3_column_int64(s, 2);
			*replace = sqlite3_column_int(s, 3) != 0;
			found = true;
		}
		sqlite3_finalize(s);
	}
	pthread_mutex_unlock(&lock);
	return found;
}

#undef AUTO_OWNED

void abs_auto_forget(const abs_auto_rule_t *r, long long job) {
	pthread_mutex_lock(&lock);
	if (auto_current_locked(r)) {
		sqlite3_stmt *s = auto_query("DELETE FROM PODCAST_SLOT WHERE rule=? AND job=? AND wanted=0", r->id);
		if (s) sqlite3_bind_int64(s, 2, job);
		auto_exec(s);
	}
	pthread_mutex_unlock(&lock);
}
