#include "tidalcache.h"
#include "src/system/core/utils.h"
#include <pthread.h>
#include <stdbool.h>

// Only the list UI requests this worker. It never waits behind the card scan.
static bool building;

static void *build_counts(void *unused) {
	(void)unused;
	thread_be_low_priority("tidal badges");
	tidalcache_kept_album_counts(NULL, NULL, 0);
	__atomic_store_n(&building, false, __ATOMIC_RELEASE);
	return NULL;
}

bool tidalcache_list_badges(const char *const *ids, int *counts, int n) {
	if (tidalcache_album_counts(ids, counts, n, false)) return true;
	if (!tidalcache_ready() || __atomic_exchange_n(&building, true, __ATOMIC_ACQ_REL)) return false;
	pthread_t thread;
	if (pthread_create(&thread, NULL, build_counts, NULL) == 0) pthread_detach(thread);
	else __atomic_store_n(&building, false, __ATOMIC_RELEASE);
	return false;
}
