#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "src/gui/streaming/qobuzart.h"

static atomic_int fetches, decodes, blocked, unblock;
static const char source[] = "https://fixture.invalid/cover.jpg";
static const char qobuz, podcast;
static const char album[] = "https://resources.tidal.com/images/art/id/1280x1280.jpg";
static const char small[] = "https://resources.tidal.com/images/art/id/160x160.jpg";
void cover_clear_list_thumbnails(void) {}
bool cover_cached_tidal_thumbnail(const char *key, cover_image_t *out) { (void)key; (void)out; return false; }
void cover_store_tidal_thumbnail(const char *key, const cover_image_t *image) { assert(!strncmp(key,"tidal1:60:",10) && image->pixels); }

void thread_be_low_priority(const char *name) { (void)name; }

bool http_get(const char *url, char **out, size_t *len, size_t limit, int timeout) {
	(void)limit; (void)timeout;
	if (!strcmp(url, "https://fixture.invalid/stalled")) {
		blocked = 1;
		while (!unblock) nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
	} else if (!strcmp(url, "https://resources.tidal.com/images/art/id/80x80.jpg")) {
		return false; // Some TIDAL covers do not have an 80px rendition.
	} else assert(!strcmp(url, source) || !strcmp(url, small));
	fetches++;
	*out = strdup("fixture");
	assert(*out);
	*len = strlen(*out);
	return true;
}

const char *http_last_error(void) { return ""; }

bool cover_list_thumbnail(const char *path, int w, cover_image_t *out) {
	int h = w;
	assert(access(path, R_OK) == 0);
	decodes++;
	out->pixels = malloc(w * h * 2);
	assert(out->pixels);
	memset(out->pixels, 0xa5, w * h * 2);
	out->dsc.data_size = w * h * 2;
	out->dsc.data = out->pixels;
	return true;
}

bool cover_load_image_file(const char *path, int w, int h, cover_fit_t fit, cover_image_t *out) {
	assert(w == h && fit == COVER_FIT_COVER);
	return cover_list_thumbnail(path, w, out);
}

void cover_free(cover_image_t *image) {
	free(image->pixels);
	memset(image, 0, sizeof(*image));
}

static cover_image_t take(const void *owner, int slot) {
	cover_image_t image = {0};
	bool finished = false;
	for (int i = 0; i < 2000 && !finished; i++) {
		if (qobuzart_take(owner, slot, &image, &finished)) return image;
		nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
	}
	assert(!"artwork request did not return pixels");
	return image;
}

int main(int argc, char **argv) {
	assert(argc == 2);
	qobuzart_set_root(argv[1]);
	qobuzart_request(&qobuz, 0, source, 60);
	qobuzart_request(&qobuz, 1, source, 60);
	cover_image_t first = take(&qobuz, 0), second = take(&qobuz, 1);
	assert(first.pixels != second.pixels && decodes == 1 && fetches == 1);
	cover_free(&first);
	assert(second.dsc.data[0] == 0xa5);
	cover_free(&second);

	qobuzart_request(&podcast, 0, source, 60);
	first = take(&podcast, 0);
	assert(decodes == 1);
	cover_free(&first);
	qobuzart_request(&podcast, 0, source, 180);
	first = take(&podcast, 0);
	assert(decodes == 2 && first.dsc.data_size == 180 * 180 * 2);
	cover_free(&first);

	qobuzart_clear();
	qobuzart_request(&qobuz, 0, source, 60);
	first = take(&qobuz, 0);
	assert(decodes == 3 && fetches == 2);
	cover_free(&first);
	qobuzart_request(&qobuz, 0, "https://fixture.invalid/stalled", 60);
	for (int i = 0; !blocked && i < 2000; i++) nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
	assert(blocked);
	qobuzart_request(&qobuz, 1, source, 61); // disk hit, not in decoded RAM cache
	second = take(&qobuz, 1);
	cover_free(&second);
	unblock = 1;
	first = take(&qobuz, 0);
	cover_free(&first);
	int before = fetches;
	qobuzart_request_album(&qobuz, 0, album, 60);
	first = take(&qobuz, 0);
	assert(fetches == before + 1);
	cover_free(&first);
	qobuzart_clear();
	return 0;
}
