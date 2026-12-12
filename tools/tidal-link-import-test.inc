static void test_imported_folder(const char *unlabelled, tidal_album_t hint, tidal_track_t t) {
	char found[512];
	char dotted[700], cover[700], source[700];
	snprintf(source, sizeof(source), "%s/01 - Example - Song (Live).flac", unlabelled);
	snprintf(dotted, sizeof(dotted), "%s/01. Example - Song.flac", unlabelled);
	snprintf(cover, sizeof(cover), "%s/cover.jpg", unlabelled);
	assert(rename(source, cover) == 0 && !tidalcache_has_album_folder(&hint));
	assert(rename(cover, dotted) == 0 && tidalcache_has_album_folder(&hint));
	t.track_number = 2;
	assert(!tidalcache_link_album_tracks(&hint, &t, 1));
	t.track_number = 1;
	assert(tidalcache_link_album_tracks(&hint, &t, 1) == 1);
	assert(tidalcache_find(t.id, found, sizeof(found)) && !strcmp(found, dotted));
	assert(tidalcache_remove_track(t.id) && rename(dotted, source) == 0);
}
