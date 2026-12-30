#include "src/system/streaming/tidalsaved.h"
#include "src/system/db/sqlite3.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
	assert(argc == 2);
	const char *root = argv[1];
	tidal_album_t out[2];
	tidal_album_t a = {.id_text = "12", .title = "Eine Nacht / Live", .artist = "Artist's Name",
		.cover = "https://example.invalid/cover", .released = "1999", .track_count = 3};
	tidal_album_t b = {.id_text = "13", .title = "Another album"};
	assert(!tidalsaved_has(root, a.id_text));
	assert(tidalsaved_list(root, 0, out, 2) == 0);
	assert(!tidalsaved_set(NULL, &a, true));
	assert(tidalsaved_list(NULL, 0, out, 2) == -1);
	assert(tidalsaved_set(root, &a, true));
	assert(tidalsaved_set(root, &a, true));
	assert(tidalsaved_has(root, a.id_text));
	assert(tidalsaved_set(root, &b, true));
	assert(tidalsaved_list(root, 0, out, 1) == 1 && strcmp(out[0].id_text, b.id_text) == 0);
	assert(tidalsaved_list(root, 1, out, 2) == 1 && strcmp(out[0].id_text, a.id_text) == 0);
	assert(strcmp(out[0].title, a.title) == 0 && strcmp(out[0].artist, a.artist) == 0);
	assert(strcmp(out[0].cover, a.cover) == 0 && strcmp(out[0].released, a.released) == 0);
	assert(out[0].track_count == 3);
	assert(tidalsaved_set(root, &a, false));
	assert(tidalsaved_set(root, &a, false));
	assert(!tidalsaved_has(root, a.id_text));
	assert(tidalsaved_list(root, 0, out, 2) == 1 && strcmp(out[0].id_text, b.id_text) == 0);
	char db[768];
	assert((size_t)snprintf(db, sizeof(db), "%s/.local/tidal-saved.db", root) < sizeof(db));
	sqlite3 *legacy;
	assert(sqlite3_open_v2(db, &legacy, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK);
	assert(sqlite3_exec(legacy, "CREATE TABLE album_lists_v1(scope,list,pos,id,title,artist,cover,year,tracks,hires,account,more,folder,PRIMARY KEY(scope,list,pos));"
		"INSERT INTO album_lists_v1 VALUES('legacy',3,-1,'stamp','','','','',0,0,0,0,0),"
		"('legacy',3,0,'12','Legacy album','','','',1,0,0,0,0)", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(legacy);
	bool more=false; char cursor[512];
	assert(tidalsaved_snapshot_load(root,"legacy",3,out,2,&more,cursor)==1 && !out[0].disk_bytes);
	a.disk_bytes = UINT64_C(5368709120);
	assert(tidalsaved_snapshot_store(root,"1:SE",1,&a,1,true,"page2"));
	assert(tidalsaved_snapshot_load(root,"2:SE",1,out,2,&more,cursor)==-1);
	assert(tidalsaved_snapshot_load(root,"1:SE",2,out,2,&more,cursor)==-1);
	assert(tidalsaved_snapshot_load(root,"1:SE",1,out,2,&more,cursor)==1 && more && !strcmp(cursor,"page2") && !strcmp(out[0].artist,a.artist) && out[0].disk_bytes == a.disk_bytes);
	assert(tidalsaved_snapshot_load(root,"legacy",3,out,2,&more,cursor)==1 && !strcmp(out[0].title,"Legacy album"));
	assert(tidalsaved_snapshot_store(root,"1:SE",1,&a,0,false,NULL));
	assert(tidalsaved_snapshot_load(root,"1:SE",1,out,2,&more,cursor)==0 && !more);
	assert(tidalsaved_snapshot_store(root,"1:SE",1,NULL,0,false,NULL));
	assert(tidalsaved_snapshot_load(root,"1:SE",1,out,2,&more,cursor)==-1);
	long albums[] = {12, 13, 14};
	bool seen[3];
	assert(sqlite3_open_v2(db, &legacy, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK);
	assert(sqlite3_exec(legacy, "INSERT INTO album_lists_v1(scope,list,pos,id) VALUES('prior',1,0,'13')", NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(legacy);
	assert(tidalsaved_favourite_history(root, "prior", NULL, 0, albums, seen, 3));
	assert(!seen[0] && seen[1] && !seen[2]);
	assert(tidalsaved_favourite_history(root, "1:SE", &albums[2], 1, albums, seen, 3));
	assert(seen[0] && !seen[1] && seen[2]);
	assert(tidalsaved_favourite_history(root, "2:SE", NULL, 0, albums, seen, 3));
	assert(!seen[0] && !seen[1] && !seen[2]);
	const long ids[] = {3, 1, 3, 2};
	long actual[4];
	tidal_playlist_t playlist[2];
	assert(tidalsaved_playlist_set(root, "p1", "Offline mix", ids, 4));
	assert(tidalsaved_playlists(root, 0, playlist, 2) == 1);
	assert(strcmp(playlist[0].id, "p1") == 0 && strcmp(playlist[0].name, "Offline mix") == 0);
	assert(tidalsaved_playlist_tracks(root, "p1", 0, actual, 4) == 4);
	assert(memcmp(ids, actual, sizeof(ids)) == 0);
	assert(tidalsaved_playlist_set(root, "p1", "Updated", ids + 1, 2));
	assert(tidalsaved_playlist_tracks(root, "p1", 1, actual, 4) == 1 && actual[0] == 3);
	FILE *bad = fopen(db, "wb");
	assert(bad && fputs("not a database", bad) >= 0 && fclose(bad) == 0);
	assert(tidalsaved_list(root, 0, out, 2) == -1);
	puts("tidalsaved-test: persisted albums, storage errors and offline playlist order passed");
}
