// Included by the stubbed browse harness, using its request spy and active profile.
static void latest_window_tests(const abs_auth_snapshot_t *auth) {
	bool more = false;
	snprintf(spy.body, sizeof(spy.body), "{\"episodes\":[{\"id\":\"ep\",\"libraryItemId\":\"show\","
		"\"podcastId\":\"internal\",\"title\":\"Episode\",\"publishedAt\":1700000000000,\"duration\":60}]}");
	abs_episode_row_t episodes[ABS_PAGE_LIMIT];
	expect_int("latest episodes", audiobookshelf_latest_episodes(auth, "lib", 2, episodes, 2, &more, NULL), 1);
	expect_str("latest route", captured_path(), "/api/libraries/lib/recent-episodes?limit=2&page=2");
	expect_str("episode parent", episodes[0].show_id, "show");
	expect_str("episode identity", episodes[0].episode_id, "ep");
	assert(episodes[0].published_ms == 1700000000000LL && !more);
	spy_oversize = true;
	expect_int("truncated latest page retried as two half pages",
		audiobookshelf_latest_episodes(auth, "lib", 2, episodes, 2, &more, NULL), 2);
	expect_str("second half preserves logical offset", captured_path(),
		"/api/libraries/lib/recent-episodes?limit=1&page=5");
	assert(more);
	snprintf(spy.body, sizeof(spy.body), "{\"episodes\":null}");
	expect_int("malformed episode list", audiobookshelf_latest_episodes(auth, "lib", 0, episodes, 2, &more, NULL), -1);

	// The last 10 positions start at 40, not 10. A split retry must keep that offset.
	char *body = spy.body, *end = spy.body + sizeof(spy.body);
	body += snprintf(body, (size_t)(end - body), "{\"episodes\":[");
	for (int i = 0; i < 5; i++)
		body += snprintf(body, (size_t)(end - body), "%s{\"libraryItemId\":\"show\",\"id\":\"e%d\"}", i ? "," : "", i);
	strcpy(body, "]}");
	spy_oversize = true;
	expect_int("split final page", audiobookshelf_latest_episodes(auth, "lib", 1, episodes, 40, &more, NULL), 10);
	expect_str("split stops at 50", captured_path(), "/api/libraries/lib/recent-episodes?limit=5&page=9");
	assert(!more);

	// Four positions remain at offset 46. Shrinking the wire page would move its start.
	expect_int("unaligned last page", audiobookshelf_latest_episodes(auth, "lib", 2, episodes, 23, &more, NULL), 4);
	expect_str("unaligned offset", captured_path(), "/api/libraries/lib/recent-episodes?limit=23&page=2");
	expect_str("last eligible episode", episodes[3].episode_id, "e3");
	assert(!more);
	// An invalid identity consumes its slot rather than promoting the fifth result.
	char *bad = strstr(spy.body, "e0");
	assert(bad);
	bad[0] = '/';
	expect_int("no backfill", audiobookshelf_latest_episodes(auth, "lib", 2, episodes, 23, &more, NULL), 3);
	expect_str("last eligible after skip", episodes[2].episode_id, "e3");
	assert(!more);
	spy.url[0] = 0;
	more = true;
	expect_int("past Latest", audiobookshelf_latest_episodes(auth, "lib", 2, episodes, 40, &more, NULL), 0);
	assert(!more && !spy.url[0]);
	more = true;
	expect_int("past Heard", audiobookshelf_recent_heard(auth, NULL, "owner", "lib", 2, episodes, 40, &more, NULL), 0);
	assert(!more && !spy.url[0]);
}
