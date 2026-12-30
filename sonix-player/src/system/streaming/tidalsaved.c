#include "tidalsaved.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#include "src/system/db/sqlite3.h"

static sqlite3 *open_db(const char *root, bool write) {
	char path[512];
	struct stat st;
	if (!root || !*root || stat(root, &st) != 0 || !S_ISDIR(st.st_mode) ||
		snprintf(path, sizeof(path), "%s/.local", root) >= (int)sizeof(path)) {
		return NULL;
	}
	if (write && mkdir(path, 0755) != 0 && errno != EEXIST) {
		return NULL;
	}
	if (snprintf(path, sizeof(path), "%s/.local/tidal-saved.db", root) >= (int)sizeof(path)) {
		return NULL;
	}
	sqlite3 *db = NULL;
	int flags = write ? SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE : SQLITE_OPEN_READONLY;
	if (sqlite3_open_v2(path, &db, flags, NULL) != SQLITE_OK) {
		sqlite3_close(db);
		return NULL;
	}
	sqlite3_busy_timeout(db, 500);
	if (write && sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS saved("
		"id TEXT UNIQUE NOT NULL,title TEXT,artist TEXT,cover TEXT,released TEXT,tracks INTEGER)",
		NULL, NULL, NULL) != SQLITE_OK) {
		sqlite3_close(db);
		return NULL;
	}
	return db;
}

static bool snapshot_schema(sqlite3 *db);

static bool history_schema(sqlite3 *db) {
	return sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS favourite_history("
		"scope TEXT, album INTEGER, PRIMARY KEY(scope,album))", NULL, NULL, NULL) == SQLITE_OK;
}

// Keep evidence even when a refresh or an explicit unfavourite replaces the snapshot.
static bool remember_snapshot(sqlite3 *db) {
	return history_schema(db) && sqlite3_exec(db, "INSERT OR IGNORE INTO favourite_history "
		"SELECT scope,CAST(id AS INTEGER) FROM album_lists_v1 WHERE list=1 AND pos>=0 "
		"AND id=CAST(CAST(id AS INTEGER) AS TEXT) AND CAST(id AS INTEGER)>0", NULL, NULL, NULL) == SQLITE_OK;
}

bool tidalsaved_favourite_history(const char *root, const char *scope, const long *current, int count,
	const long *albums, bool *seen, int tracks) {
	if (!scope || !*scope) return false;
	sqlite3 *db = open_db(root, true);
	if (!db) return false;
	bool ok = sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK && snapshot_schema(db) && remember_snapshot(db);
	const char *sql[] = {"INSERT OR IGNORE INTO favourite_history VALUES(?,?)",
		"SELECT 1 FROM favourite_history WHERE scope=? AND album=?"};
	for (int query = 0; ok && query < 2; query++) {
		sqlite3_stmt *s = NULL;
		ok = sqlite3_prepare_v2(db, sql[query], -1, &s, NULL) == SQLITE_OK &&
			sqlite3_bind_text(s, 1, scope, -1, SQLITE_STATIC) == SQLITE_OK;
		for (int i = 0; ok && i < (query ? tracks : count); i++) {
			ok = sqlite3_bind_int64(s, 2, query ? albums[i] : current[i]) == SQLITE_OK;
			int rc = ok ? sqlite3_step(s) : SQLITE_ERROR;
			if (query) seen[i] = rc == SQLITE_ROW;
			ok = (rc == SQLITE_DONE || (query && rc == SQLITE_ROW)) && sqlite3_reset(s) == SQLITE_OK;
		}
		sqlite3_finalize(s);
	}
	ok = ok && sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
	sqlite3_close(db);
	return ok;
}

static bool snapshot_schema(sqlite3 *db) {
	if (sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS album_lists_v1("
		"scope,list,pos,id,title,artist,cover,year,tracks,hires,account,more,folder,disk_bytes,"
		"PRIMARY KEY(scope,list,pos))", NULL, NULL, NULL) != SQLITE_OK) return false;
	sqlite3_stmt *probe = NULL;
	bool exists = sqlite3_prepare_v2(db, "SELECT disk_bytes FROM album_lists_v1 LIMIT 0", -1, &probe, NULL) == SQLITE_OK;
	sqlite3_finalize(probe);
	return exists || sqlite3_exec(db, "ALTER TABLE album_lists_v1 ADD COLUMN disk_bytes INTEGER NOT NULL DEFAULT 0",
		NULL, NULL, NULL) == SQLITE_OK;
}

// Position -1 is the header, so an empty result is distinct from a cache miss.
bool tidalsaved_snapshot_store(const char *root, const char *scope, int list, const tidal_album_t *rows, int count, bool more, const char *cursor) {
	if (!scope || !*scope || count < 0 || count > 200)
		return false;
	sqlite3 *db = open_db(root, true);
	if (!db)
		return false;
	sqlite3_stmt *s = NULL;
	bool ok = sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK && snapshot_schema(db) &&
		(list != 1 || remember_snapshot(db)) &&
			  sqlite3_prepare_v2(db, "DELETE FROM album_lists_v1 WHERE scope=?1 AND list=?2", -1, &s, NULL) == SQLITE_OK && sqlite3_bind_text(s, 1, scope, -1, SQLITE_STATIC) == SQLITE_OK && sqlite3_bind_int(s, 2, list) == SQLITE_OK && sqlite3_step(s) == SQLITE_DONE;
	sqlite3_finalize(s);
	s = NULL;
	if (ok && rows)
		ok = sqlite3_prepare_v2(db, "INSERT INTO album_lists_v1 VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)", -1, &s, NULL) == SQLITE_OK;
	for (int i = -1; ok && rows && i < count; i++) {
		const tidal_album_t empty = {0}, *a = i < 0 ? &empty : &rows[i];
		const char *strings[] = {i < 0 && cursor ? cursor : a->id_text, a->title, a->artist, a->cover, a->released};
		const int numbers[] = {a->track_count, a->hires, a->saved_on_account, more, a->local_folder};
		ok = sqlite3_bind_text(s, 1, scope, -1, SQLITE_STATIC) == SQLITE_OK && sqlite3_bind_int(s, 2, list) == SQLITE_OK && sqlite3_bind_int(s, 3, i) == SQLITE_OK;
		for (int k = 0; ok && k < 5; k++)
			ok = sqlite3_bind_text(s, k + 4, strings[k], -1, SQLITE_TRANSIENT) == SQLITE_OK;
		for (int k = 0; ok && k < 5; k++)
			ok = sqlite3_bind_int(s, k + 9, numbers[k]) == SQLITE_OK;
		ok = ok && sqlite3_bind_int64(s, 14, (sqlite3_int64)a->disk_bytes) == SQLITE_OK && sqlite3_step(s) == SQLITE_DONE;
		sqlite3_reset(s);
	}
	sqlite3_finalize(s);
	ok = ok && (list != 1 || remember_snapshot(db)) && sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
	sqlite3_close(db);
	return ok;
}

static const char *column_text(sqlite3_stmt *, int);
int tidalsaved_snapshot_load(const char *root, const char *scope, int list, tidal_album_t *rows, int max, bool *more, char cursor[512]) {
	if (!scope || !*scope)
		return -1;
	sqlite3 *db = open_db(root, false);
	if (!db)
		return -1;
	sqlite3_stmt *s = NULL;
	int n = -1;
	#define COLUMNS "SELECT pos,id,title,artist,cover,year,tracks,hires,account,more,folder,"
#define FROM_LIST " FROM album_lists_v1 WHERE scope=? AND list=? ORDER BY pos"
	int prepared = sqlite3_prepare_v2(db, COLUMNS "disk_bytes" FROM_LIST, -1, &s, NULL);
	if (prepared != SQLITE_OK) prepared = sqlite3_prepare_v2(db, COLUMNS "0" FROM_LIST, -1, &s, NULL);
#undef FROM_LIST
#undef COLUMNS
	if (prepared == SQLITE_OK &&
		sqlite3_bind_text(s, 1, scope, -1, SQLITE_STATIC) == SQLITE_OK && sqlite3_bind_int(s, 2, list) == SQLITE_OK) {
		int rc;
		while ((rc = sqlite3_step(s)) == SQLITE_ROW) {
			if (sqlite3_column_int(s, 0) != n || n >= max) {
				n = -1;
				break;
			}
			if (n == -1) {
				if (cursor)
					snprintf(cursor, 512, "%s", column_text(s, 1));
				*more = sqlite3_column_int(s, 9) != 0;
				n = 0;
				continue;
			}
			tidal_album_t *a = &rows[n++];
			*a = (tidal_album_t){0};
			snprintf(a->id_text, sizeof(a->id_text), "%s", column_text(s, 1));
			a->id = atol(a->id_text);
			snprintf(a->title, sizeof(a->title), "%s", column_text(s, 2));
			snprintf(a->artist, sizeof(a->artist), "%s", column_text(s, 3));
			snprintf(a->cover, sizeof(a->cover), "%s", column_text(s, 4));
			snprintf(a->released, sizeof(a->released), "%s", column_text(s, 5));
			a->track_count = sqlite3_column_int(s, 6);
			a->hires = sqlite3_column_int(s, 7) != 0;
			a->saved_on_account = sqlite3_column_int(s, 8) != 0;
			a->local_folder = sqlite3_column_int(s, 10) != 0;
			sqlite3_int64 bytes = sqlite3_column_int64(s, 11);
			if (bytes > 0) a->disk_bytes = (uint64_t)bytes;
		}
		if (rc != SQLITE_DONE)
			n = -1;
	}
	sqlite3_finalize(s);
	sqlite3_close(db);
	return n;
}

bool tidalsaved_has(const char *root, const char *id) {
	sqlite3 *db = open_db(root, false);
	if (!db) {
		return false;
	}
	sqlite3_stmt *stmt = NULL;
	bool found = sqlite3_prepare_v2(db, "SELECT 1 FROM saved WHERE id=?1", -1, &stmt, NULL) == SQLITE_OK &&
		sqlite3_bind_text(stmt, 1, id, -1, SQLITE_TRANSIENT) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW;
	sqlite3_finalize(stmt);
	sqlite3_close(db);
	return found;
}

bool tidalsaved_set(const char *root, const tidal_album_t *album, bool saved) {
	if (!album || !album->id_text[0]) {
		return false;
	}
	sqlite3 *db = open_db(root, true);
	if (!db) {
		return false;
	}
	sqlite3_stmt *stmt = NULL;
	const char *sql = saved ? "INSERT OR IGNORE INTO saved(id,title,artist,cover,released,tracks) VALUES(?,?,?,?,?,?)"
		: "DELETE FROM saved WHERE id=?1";
	bool ok = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK &&
		sqlite3_bind_text(stmt, 1, album->id_text, -1, SQLITE_TRANSIENT) == SQLITE_OK;
	if (ok && saved) {
		ok = sqlite3_bind_text(stmt, 2, album->title, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
			sqlite3_bind_text(stmt, 3, album->artist, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
			sqlite3_bind_text(stmt, 4, album->cover, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
			sqlite3_bind_text(stmt, 5, album->released, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
			sqlite3_bind_int(stmt, 6, album->track_count) == SQLITE_OK;
	}
	ok = ok && sqlite3_step(stmt) == SQLITE_DONE;
	sqlite3_finalize(stmt);
	sqlite3_close(db);
	return ok;
}

static const char *column_text(sqlite3_stmt *stmt, int index) {
	const unsigned char *value = sqlite3_column_text(stmt, index);
	return value ? (const char *)value : "";
}

int tidalsaved_list(const char *root, int offset, tidal_album_t *out, int max) {
	if (!out || max <= 0 || offset < 0) return -1;
	char path[512];
	struct stat st;
	if (!root || !root[0] || stat(root, &st) != 0 || !S_ISDIR(st.st_mode) ||
		snprintf(path, sizeof(path), "%s/.local/tidal-saved.db", root) >= (int)sizeof(path)) return -1;
	if (stat(path, &st) != 0) return errno == ENOENT ? 0 : -1;
	if (!S_ISREG(st.st_mode)) return -1;
	sqlite3 *db = open_db(root, false);
	if (!db) return -1;
	sqlite3_stmt *stmt = NULL;
	int count = 0, rc = SQLITE_ERROR;
	if (sqlite3_prepare_v2(db, "SELECT id,title,artist,cover,released,tracks FROM saved "
			"ORDER BY rowid DESC LIMIT ?1 OFFSET ?2", -1, &stmt, NULL) == SQLITE_OK &&
		sqlite3_bind_int(stmt, 1, max) == SQLITE_OK && sqlite3_bind_int(stmt, 2, offset) == SQLITE_OK) {
		while (count < max && (rc = sqlite3_step(stmt)) == SQLITE_ROW) {
			tidal_album_t *album = &out[count++];
			*album = (tidal_album_t){0};
			snprintf(album->id_text, sizeof(album->id_text), "%s", column_text(stmt, 0));
			snprintf(album->title, sizeof(album->title), "%s", column_text(stmt, 1));
			snprintf(album->artist, sizeof(album->artist), "%s", column_text(stmt, 2));
			snprintf(album->cover, sizeof(album->cover), "%s", column_text(stmt, 3));
			snprintf(album->released, sizeof(album->released), "%s", column_text(stmt, 4));
			album->track_count = sqlite3_column_int(stmt, 5);
		}
	}
	sqlite3_finalize(stmt);
	sqlite3_close(db);
	return rc == SQLITE_DONE || (rc == SQLITE_ROW && count == max) ? count : -1;
}

bool tidalsaved_playlist_set(const char *root, const char *id, const char *name, const long *tracks, int count) {
	if (!id || !*id || !name || !tracks || count <= 0) return false;
	sqlite3 *db = open_db(root, true);
	if (!db) return false;
	bool ok = sqlite3_exec(db, "CREATE TABLE IF NOT EXISTS offline_playlist(id TEXT PRIMARY KEY,name TEXT);"
		"CREATE TABLE IF NOT EXISTS offline_track(id TEXT,pos INTEGER,track INTEGER,PRIMARY KEY(id,pos));BEGIN",
		NULL, NULL, NULL) == SQLITE_OK;
	sqlite3_stmt *stmt = NULL;
	ok = ok && sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO offline_playlist VALUES(?,?)", -1, &stmt, NULL) == SQLITE_OK &&
		sqlite3_bind_text(stmt, 1, id, -1, SQLITE_TRANSIENT) == SQLITE_OK &&
		sqlite3_bind_text(stmt, 2, name, -1, SQLITE_TRANSIENT) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_DONE;
	sqlite3_finalize(stmt);
	stmt = NULL;
	ok = ok && sqlite3_prepare_v2(db, "DELETE FROM offline_track WHERE id=?", -1, &stmt, NULL) == SQLITE_OK &&
		sqlite3_bind_text(stmt, 1, id, -1, SQLITE_TRANSIENT) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_DONE;
	sqlite3_finalize(stmt);
	stmt = NULL;
	ok = ok && sqlite3_prepare_v2(db, "INSERT INTO offline_track VALUES(?,?,?)", -1, &stmt, NULL) == SQLITE_OK &&
		sqlite3_bind_text(stmt, 1, id, -1, SQLITE_TRANSIENT) == SQLITE_OK;
	for (int i = 0; ok && i < count; i++) {
		ok = sqlite3_bind_int(stmt, 2, i) == SQLITE_OK && sqlite3_bind_int64(stmt, 3, tracks[i]) == SQLITE_OK &&
			sqlite3_step(stmt) == SQLITE_DONE && sqlite3_reset(stmt) == SQLITE_OK;
	}
	sqlite3_finalize(stmt);
	bool committed = sqlite3_exec(db, ok ? "COMMIT" : "ROLLBACK", NULL, NULL, NULL) == SQLITE_OK;
	sqlite3_close(db);
	return ok && committed;
}

int tidalsaved_playlists(const char *root, int offset, tidal_playlist_t *out, int max) {
	if (!out || offset < 0 || max <= 0) return 0;
	sqlite3 *db = open_db(root, false);
	if (!db) return 0;
	sqlite3_stmt *stmt = NULL;
	int count = 0;
	if (sqlite3_prepare_v2(db, "SELECT id,name FROM offline_playlist ORDER BY name COLLATE NOCASE,id LIMIT ? OFFSET ?",
			-1, &stmt, NULL) == SQLITE_OK) {
		sqlite3_bind_int(stmt, 1, max);
		sqlite3_bind_int(stmt, 2, offset);
		while (count < max && sqlite3_step(stmt) == SQLITE_ROW) {
			tidal_playlist_t *p = &out[count++];
			*p = (tidal_playlist_t){0};
			snprintf(p->id, sizeof(p->id), "%s", column_text(stmt, 0));
			snprintf(p->name, sizeof(p->name), "%s", column_text(stmt, 1));
		}
	}
	sqlite3_finalize(stmt);
	sqlite3_close(db);
	return count;
}

int tidalsaved_playlist_tracks(const char *root, const char *id, int offset, long *out, int max) {
	if (!out || !id || offset < 0 || max <= 0) return 0;
	sqlite3 *db = open_db(root, false);
	if (!db) return 0;
	sqlite3_stmt *stmt = NULL;
	int count = 0;
	if (sqlite3_prepare_v2(db, "SELECT track FROM offline_track WHERE id=? ORDER BY pos LIMIT ? OFFSET ?",
			-1, &stmt, NULL) == SQLITE_OK) {
		sqlite3_bind_text(stmt, 1, id, -1, SQLITE_TRANSIENT);
		sqlite3_bind_int(stmt, 2, max);
		sqlite3_bind_int(stmt, 3, offset);
		while (count < max && sqlite3_step(stmt) == SQLITE_ROW) out[count++] = (long)sqlite3_column_int64(stmt, 0);
	}
	sqlite3_finalize(stmt);
	sqlite3_close(db);
	return count;
}
