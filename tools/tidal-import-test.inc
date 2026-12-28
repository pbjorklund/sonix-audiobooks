// Indexed paths are untrusted hints. The queue reads the current file's tags
// and verifies the audio, even for an exact match on the embedded track ID.
#include "src/system/library/library.h"
#include "src/system/streaming/tidal_import.h"

static char indexed_path[512], import_path[512];
static song_metadata_t import_tags, second_tags;
static char second_path[512], duplicate_path[512];
static bool album_fixture;
static uint64_t album_frames = 441000;
enum { SEQUENCE_COUNT = 10 };
static char sequence_paths[SEQUENCE_COUNT][512];
static song_metadata_t sequence_tags[SEQUENCE_COUNT];
static int sequence_count, timing_error;
static bool in_library, cancel_at_read, swap_at_read;
static const tidal_track_t *enqueue_at_probe;

// A single request can arrive while a collector is checking the end of a file.
static void enqueue_during_probe(void) {
	assert(tidalkeep_enqueue(enqueue_at_probe) == TIDALKEEP_ADDED);
	enqueue_at_probe = NULL;
}

int library_for_each(library_list_t kind, library_filter_t filter, const char *value, library_row_cb cb, void *user) {
	assert(kind == LIBRARY_LIST_TRACKS && filter == LIBRARY_FILTER_ALBUM);
	if (strcmp(value, "Fixture Record")) return 0;
	if (sequence_count) {
		in_library = true;
		for (int i = 0; i < sequence_count; i++) assert(cb("Song", sequence_paths[i], "Performer", user));
		in_library = false;
		return sequence_count;
	}
	if (!indexed_path[0]) return 0;
	in_library = true;
	assert(cb("Old name", indexed_path, "Performer", user));
	if (*second_path) assert(cb("Two", second_path, "Performer", user));
	if (*duplicate_path) assert(cb("Duplicate", duplicate_path, "Performer", user));
	in_library = false;
	return 1;
}

void metadata_read(const char *path, song_metadata_t *out) {
	assert(!in_library);
	for (int i = 0; i < sequence_count; i++) {
		if (strcmp(path, sequence_paths[i])) continue;
		*out = sequence_tags[i];
		album_frames = (10 + i) * 44100 + (i == 4 ? timing_error : 0);
		return;
	}
	*out = !strcmp(path, second_path) ? second_tags :
		!strcmp(path, import_path) || !strcmp(path, duplicate_path) ? import_tags : (song_metadata_t){0};
	if (cancel_at_read) tidalkeep_cancel_all();
	if (swap_at_read) {
		char other[540];
		snprintf(other, sizeof(other), "%s.other", path);
		FILE *f = fopen(other, "w");
		assert(f && fputs("replacement", f) >= 0 && !fclose(f) && !rename(other, path));
	}
}

static bool reuse_cd(const tidal_track_t *t) {
	char path[512];
	return tidalcache_find_reusable(t, TIDAL_QUALITY_LOSSLESS, path) && tidalcache_link_import(t, path);
}

static void expect_miss(const tidal_track_t *t, unsigned token) {
	int linked = 0;
	assert(tidal_import_link(t, 1, token, &linked));
	assert(!linked && !tidalcache_is_kept(t->id));
}

static void test_album_evidence(void) {
	char dir[512], found[512];
	assert(snprintf(dir, sizeof(dir), "%s/Music/Imports", root) < (int)sizeof(dir));
	assert(!mkdir(dir, 0755));
	assert(snprintf(import_path, 512, "%s/renamed.flac", dir) < 500);
	assert(snprintf(second_path, 512, "%s/two.flac", dir) < 500);
	strcpy(indexed_path, import_path);
	FILE *f = fopen(import_path, "w");
	assert(f && fputs("first", f) >= 0 && !fclose(f));
	f = fopen(second_path, "w");
	assert(f && fputs("second", f) >= 0 && !fclose(f));
	tidal_track_t tracks[2] = {{.id = 8101, .album_id = "30151", .title = "One", .album = "Fixture Record",
		.artist = "Performer", .track_number = 1, .disc_number = 1, .duration = 10, .release_year = 2021, .streamable = true}};
	tracks[1] = tracks[0];
	tracks[1].id++;
	tracks[1].track_number++;
	strcpy(tracks[1].title, "Two");
	import_tags = (song_metadata_t){.album = "Fixture Record", .artist = "Performer", .title = "One", .track_number = 1, .year = 2021};
	second_tags = import_tags;
	strcpy(second_tags.title, "Two");
	second_tags.track_number++;
	album_fixture = true;
	tidalkeep_pause(true);
	unsigned token = tidalkeep_begin_collection();
	int linked = 0;
	assert(token && tidal_import_page(tracks, 2, token, &linked, false) && !linked);
	second_tags.year++;
	assert(tidal_import_page(tracks, 2, token, &linked, true) && !linked);
	second_tags.year--;
	second_tags.tidal_track_id = 456;
	assert(tidal_import_page(tracks, 2, token, &linked, true) && !linked);
	second_tags.tidal_track_id = 0;
	assert(snprintf(duplicate_path, 512, "%s/duplicate.flac", dir) < 500);
	assert(!link(import_path, duplicate_path));
	assert(tidal_import_page(tracks, 2, token, &linked, true) && !linked);
	assert(!unlink(duplicate_path));
	duplicate_path[0] = 0;
	strcpy(tracks[0].title, "One's ... Mix-A");
	strcpy(import_tags.title, "One’s … Mix‐A (Live)");
	assert(tidal_import_page(tracks, 2, token, &linked, true) && !linked);
	strcpy(import_tags.title, "One’s … Mix‐A");
	strcpy(import_tags.artist, "Performer feat. Guest");
	assert(tidal_import_page(tracks, 2, token, &linked, true) && !linked);
	strcpy(tracks[0].album_artist, "Performer");
	strcpy(import_tags.album_artist, "Performer");
	strcpy(import_tags.artist, "Performer Two");
	assert(tidal_import_page(tracks, 2, token, &linked, true) && !linked);
	strcpy(import_tags.artist, "Performer feat. Guest");
	assert(tidal_import_page(tracks, 2, token, &linked, true) && linked == 2);
	assert(tidal_import_page(tracks, 2, token, &linked, true) && linked == 2);
	assert(tidalcache_find(8101, found, sizeof(found)) && !strcmp(found, import_path));
	assert(tidalcache_kept_quality(8102) == TIDALCACHE_QUALITY_PROTECTED);
	tidalcache_write_sidecars(&tracks[0], "audio/flac", NULL);
	char extra[540];
	snprintf(extra, sizeof(extra), "%s.tags", import_path);
	assert(access(extra, F_OK) != 0);
	assert(tidalcache_remove_track(8101) && tidalcache_remove_track(8102));
	char cd1[512], cd2[512], original[512];
	assert(snprintf(cd1, sizeof(cd1), "%s/CD1", dir) < 480);
	assert(snprintf(cd2, sizeof(cd2), "%s/Disc 2", dir) < 480);
	assert(!mkdir(cd1, 0755) && !mkdir(cd2, 0755));
	strcpy(original, import_path);
	assert(snprintf(import_path, 512, "%s/first.flac", cd1) < 500 && !rename(original, import_path));
	strcpy(indexed_path, import_path);
	strcpy(original, second_path);
	assert(snprintf(second_path, 512, "%s/second.flac", cd2) < 500 && !rename(original, second_path));
	int discs = 0;
	assert(tidal_import_page(tracks, 2, token, &discs, true) && !discs);
	tracks[1].disc_number = second_tags.disc_number = 2;
	tracks[1].track_number = second_tags.track_number = 1;
	strcpy(import_tags.artist, "Performer, Guest");
	assert(tidal_import_page(tracks, 2, token, &discs, true) && discs == 2);
	assert(tidalcache_remove_track(8101) && tidalcache_remove_track(8102));
	assert(!unlink(import_path) && !unlink(second_path) && !rmdir(cd1) && !rmdir(cd2) && !rmdir(dir));
	second_path[0] = 0;
	assert(snprintf(dir, sizeof(dir), "%s/Music/Tidal/Record [30151]", root) < (int)sizeof(dir));
	assert(!mkdir(dir, 0755));
	assert(snprintf(import_path, 512, "%s/song.flac", dir) < 500);
	strcpy(indexed_path, import_path);
	f = fopen(import_path, "w");
	assert(f && fputs("edition", f) >= 0 && !fclose(f));
	strcpy(import_tags.artist, "Other");
	expect_miss(tracks, token);
	strcpy(import_tags.artist, "Performer");
	assert(tidal_import_link(tracks, 1, token, &linked) && linked == 3);
	assert(tidalcache_remove_track(8101) && !unlink(import_path) && !rmdir(dir));
	assert(tidalkeep_end_collection(token));
	album_fixture = false;
	indexed_path[0] = import_path[0] = 0;
	tidalkeep_pause(false);
}

// Titles can be edited independently of the recordings. A different title
// may corroborate the album timeline, but must never become a linked track.
static void test_album_timeline(void) {
	static tidal_track_t tracks[SEQUENCE_COUNT];
	char dir[512];
	assert(snprintf(dir, sizeof(dir), "%s/Music/Timeline", root) < 480 && !mkdir(dir, 0755));
	sequence_count = SEQUENCE_COUNT;
	album_fixture = true;
	for (int i = 0; i < sequence_count; i++) {
		assert(snprintf(sequence_paths[i], 512, "%s/file-%d.flac", dir, i) < 500);
		FILE *f = fopen(sequence_paths[i], "w");
		assert(f && fputs("audio", f) >= 0 && !fclose(f));
		tracks[i] = (tidal_track_t){.id = 8300+i, .album_id = "30151", .album = "Fixture Record", .artist = "Performer",
			.album_artist = "Performer", .track_number = i+1, .duration = 10+i, .release_year = 2021, .streamable = true};
		sequence_tags[i] = (song_metadata_t){.album = "Fixture Record", .artist = "Performer",
			.album_artist = "Performer", .track_number = i+1, .year = 2021};
		snprintf(tracks[i].title, sizeof(tracks[i].title), "Song %d", i);
		strcpy(sequence_tags[i].title, tracks[i].title);
	}
	tidalkeep_pause(true);
	unsigned token = tidalkeep_begin_collection();
	int linked = 0, before = fetched_count;
	assert(token);
	strcpy(sequence_tags[4].title, "Song 4 (live)");
	assert(tidal_import_page(tracks, sequence_count, token, &linked, false) && !linked);
	sequence_tags[4].tidal_track_id = 12345;
	assert(tidal_import_page(tracks, sequence_count, token, &linked, true) && !linked);
	sequence_tags[4].tidal_track_id = 0;
	sequence_tags[4].year++;
	assert(tidal_import_page(tracks, sequence_count, token, &linked, true) && !linked);
	sequence_tags[4].year--;
	strcpy(sequence_tags[4].artist, "Other");
	assert(tidal_import_page(tracks, sequence_count, token, &linked, true) && !linked);
	strcpy(sequence_tags[4].artist, "Performer");
	timing_error = 22051; // within the usual tolerance, but rounds to another second
	assert(tidal_import_page(tracks, sequence_count, token, &linked, true) && !linked);
	timing_error = 22049;
	strcpy(sequence_tags[5].title, "Another title");
	assert(tidal_import_page(tracks, sequence_count, token, &linked, true) && !linked);
	strcpy(sequence_tags[5].title, tracks[5].title);
	strcpy(sequence_tags[0].title, "Different opener");
	assert(tidal_import_page(tracks, sequence_count, token, &linked, true) && !linked);
	strcpy(sequence_tags[0].title, tracks[0].title);
	strcpy(sequence_tags[7].title, "Different title");
	strcpy(sequence_tags[2].title, "Third difference");
	assert(tidal_import_page(tracks, sequence_count, token, &linked, true) && !linked);
	strcpy(sequence_tags[2].title, tracks[2].title);
	assert(tidal_import_page(tracks, sequence_count, token, &linked, true) && linked == 8);
	assert(tidal_import_page(tracks, sequence_count, token, &linked, true) && linked == 8);
	for (int i = 0; i < sequence_count; i++) {
		bool matched = i != 4 && i != 7;
		assert(tidalcache_is_kept(tracks[i].id) == matched);
		assert(tidalkeep_collect(token, &tracks[i]) == (matched ? TIDALKEEP_SKIPPED : TIDALKEEP_ADDED));
		if (matched) assert(tidalcache_remove_track(tracks[i].id));
		assert(!unlink(sequence_paths[i]));
	}
	assert(tidalkeep_end_collection(token) && tidalkeep_state().pending == 2 && fetched_count == before);
	tidalkeep_cancel_all();
	tidalkeep_pause(false);
	assert(!rmdir(dir));
	sequence_count = timing_error = 0;
	album_fixture = false;
	album_frames = 441000;
}

static void test_indexed_import(void) {
	char dir[600], sidecar[540], found[512];
	assert(snprintf(dir, sizeof(dir), "%s/Music/Tidal/Renamed", root) < (int)sizeof(dir));
	assert(mkdir(dir, 0755) == 0);
	assert(snprintf(import_path, sizeof(import_path), "%s/old title.flac", dir) < (int)sizeof(import_path));
	FILE *file = fopen(import_path, "w");
	assert(file && fputs("audio fixture", file) >= 0 && !fclose(file));
	assert(snprintf(indexed_path, sizeof(indexed_path), "%s/music/Tidal/Renamed/old title.flac", root) < (int)sizeof(indexed_path));
	tidal_track_t t = {.id = 340, .album_id = "30151", .title = "New title", .album = "Fixture Record",
		.artist = "Performer", .track_number = 3, .disc_number = 2, .streamable = true};
	import_tags = (song_metadata_t){.tidal_track_id = 340, .album = "Fixture Record", .track_number = 3, .disc_number = 2};
	assert(tidal_import_path(indexed_path, t.album_id, found) && !strcmp(found, import_path));
	assert(!tidal_import_path("/other-card/Music/Tidal/no.flac", t.album_id, found));
	assert(snprintf(sidecar, sizeof(sidecar), "%s/../Renamed/old title.flac", dir) < (int)sizeof(sidecar));
	assert(!tidal_import_path(sidecar, t.album_id, found) && !tidalcache_link_import(&t, sidecar));
	assert(snprintf(sidecar, sizeof(sidecar), "%s/Music/Tidal/Link", root) < (int)sizeof(sidecar));
	assert(!symlink(dir, sidecar));
	char via_link[600];
	snprintf(via_link, sizeof(via_link), "%s/old title.flac", sidecar);
	assert(!tidal_import_path(via_link, t.album_id, found) && !tidalcache_link_import(&t, via_link));
	assert(!unlink(sidecar));
	// A year alone isn't an edition ID, but the ID before a year is binding.
	char edition[540], alias[600];
	assert(snprintf(edition, sizeof(edition), "%s [11223] [2004]", dir) < (int)sizeof(edition));
	assert(!rename(dir, edition));
	snprintf(alias, sizeof(alias), "%s/old title.flac", edition);
	assert(!tidal_import_path(alias, t.album_id, found) && tidal_import_path(alias, "11223", found));
	assert(!rename(edition, dir));
	tidalkeep_pause(true);
	unsigned token = tidalkeep_begin_collection();
	int before = fetched_count;
	assert(token);
	for (int i = 0; i < 2; i++) {
		snprintf(sidecar, sizeof(sidecar), "%s%s", import_path, i ? ".tags" : ".incompleto");
		file = fopen(sidecar, "w");
		assert(file && !fclose(file));
		expect_miss(&t, token);
		assert(!unlink(sidecar));
	}
	for (long id = -1; id <= 1; id++) {
		import_tags.tidal_track_id = id < 1 ? id : t.id + 1;
		expect_miss(&t, token);
	}
	import_tags.tidal_track_id = t.id;
	import_tags.disc_number = 1;
	expect_miss(&t, token);
	import_tags.disc_number = 0;
	expect_miss(&t, token);
	import_tags.disc_number = 2;
	import_tags.track_number = 0;
	expect_miss(&t, token);
	import_tags.track_number = 3;
	strcpy(import_tags.album, "Another edition");
	expect_miss(&t, token);
	strcpy(import_tags.album, t.album);
	source_rate = 32000;
	expect_miss(&t, token);
	source_rate = 44100;
	source_bits = 12;
	expect_miss(&t, token);
	source_bits = 16;
	short_audio = true;
	expect_miss(&t, token);
	short_audio = false;
	t.duration = 90;
	expect_miss(&t, token);
	t.duration = 0;
	swap_at_read = true;
	expect_miss(&t, token);
	swap_at_read = false;
	int linked = 3;
	low_space = true;
	assert(!tidal_import_link(&t, 1, token, &linked) && linked == 3 && !tidalcache_is_kept(t.id));
	low_space = false;
	enqueue_at_probe = &t;
	expect_miss(&t, token);
	assert(!enqueue_at_probe && tidalkeep_state().pending == 1);
	cancel_at_read = true;
	expect_miss(&t, token);
	cancel_at_read = false;
	assert(!tidalkeep_end_collection(token));
	token = tidalkeep_begin_collection();
	source_bits = 24;
	source_rate = 96000;
	linked = 0;
	assert(tidal_import_link(&t, 1, token, &linked) && linked == 1);
	assert(tidal_import_link(&t, 1, token, &linked) && linked == 1);
	assert(tidalkeep_collect(token, &t) == TIDALKEEP_SKIPPED && tidalkeep_end_collection(token));
	assert(tidalkeep_state().paused && !tidalkeep_state().pending && fetched_count == before);
	assert(tidalcache_kept_quality(t.id) == TIDALCACHE_QUALITY_PROTECTED);
	assert(tidalcache_find(t.id, found, sizeof(found)) && !strcmp(found, import_path));
	assert(!tidalcache_remove_album(t.album_id, t.artist, indexed_path));
	assert(tidalkeep_enqueue_quality(&t, TIDAL_QUALITY_LOSSLESS, true) == TIDALKEEP_SKIPPED);
	assert(tidalcache_remove_track(t.id) && access(import_path, R_OK) == 0);
	source_bits = 16;
	source_rate = 44100;
	assert(tidalkeep_enqueue(&t) == TIDALKEEP_ADDED);
	tidalkeep_pause(false);
	tidalkeep_state_t state;
	drain(&state);
	assert(!state.failed && fetched_count == before && tidalcache_is_kept(t.id));
	assert(tidalcache_remove_track(t.id));
	// The old filename path cannot rescue a conflicting or sub-CD import.
	assert(snprintf(edition, sizeof(edition), "%s/Music/Tidal/Performer", root) < (int)sizeof(edition));
	assert(!mkdir(edition, 0755));
	assert(snprintf(dir, sizeof(dir), "%s/Fixture Record", edition) < (int)sizeof(dir));
	assert(!mkdir(dir, 0755));
	assert(snprintf(found, sizeof(found), "%s/02-03 - Performer - New title.flac", dir) < (int)sizeof(found));
	assert(!rename(import_path, found));
	strcpy(import_path, found);
	import_tags.track_number = 4;
	assert(!reuse_cd(&t));
	tidal_album_t album = {.artist = "Performer", .id_text = "30151", .title = "Fixture Record"};
	assert(!tidalcache_link_album_tracks(&album, &t, 1));
	import_tags.tidal_track_id = 0;
	assert(!reuse_cd(&t));
	import_tags.track_number = 3;
	strcpy(import_tags.title, "Other edition");
	assert(!reuse_cd(&t));
	import_tags.title[0] = 0;
	import_tags.tidal_track_id = -1;
	assert(!reuse_cd(&t));
	import_tags.tidal_track_id = t.id;
	source_rate = 32000;
	assert(!reuse_cd(&t));
	source_rate = 44100;
	assert(reuse_cd(&t) && tidalcache_remove_track(t.id));
	strcpy(strrchr(found, '.'), ".m4a");
	assert(!rename(import_path, found) && !reuse_cd(&t));
	assert(tidalcache_find_reusable(&t, TIDAL_QUALITY_HIGH, sidecar) && !strcmp(sidecar, found));
	assert(!unlink(found) && !rmdir(dir) && !rmdir(edition));
	assert(snprintf(dir, sizeof(dir), "%s/Music/Tidal/Renamed", root) < (int)sizeof(dir) && !rmdir(dir));
	indexed_path[0] = import_path[0] = 0;
	test_album_evidence();
	test_album_timeline();
}
