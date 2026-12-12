#pragma once
#include "tidal.h"
#define TIDAL_PAGE_LIMIT 50
int tidal_link_list_albums(const tidal_album_t *result_albums, int visible, bool all_favourites, char *error, size_t cap);
