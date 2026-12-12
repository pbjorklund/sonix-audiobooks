#pragma once
#include "tidalcache.h"
#include <dirent.h>

typedef struct {
	char album[TIDAL_TITLE_MAX];
	char album_artist[TIDAL_NAME_MAX];
	char title[TIDAL_TITLE_MAX];
	char artist[TIDAL_NAME_MAX];
	char album_id[TIDAL_ID_MAX];
	long id;
	int track_number;
	int disc_number;
	bool playlist_only, imported;
	char path[512];
	uint64_t bytes;
} kept_entry_t;

bool tidal_has_loose_audio(DIR *dir);
bool tidal_prime_rows(const char *music_dir, void (*migrate)(long));
int tidal_scan_rows(kept_entry_t **out, bool (*should_yield)(void));
// Only browse and badge workers borrow rows. Always release a successful borrow.
int tidal_borrow_rows(kept_entry_t **out, bool (*should_yield)(void));
void tidal_release_rows(void);
