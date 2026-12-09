#include "src/gui/shell/download_progress.h"
#include "src/gui/shell/animpark.h"
#include "src/gui/shell/theme.h"

#include <assert.h>
#include <limits.h>
#include <stdio.h>

lv_font_t font_ui_14; // Required by the app's LVGL configuration; no text is drawn here.
static theme_palette_t palette;
const theme_palette_t *theme(void) { return &palette; }
void theme_register_refresh(theme_refresh_cb_t cb) { (void)cb; }
bool power_screen_is_on(void) { return true; }

static void advance(unsigned ms) {
	for (unsigned elapsed = 0; elapsed < ms; elapsed += 10) {
		lv_tick_inc(10);
		lv_timer_handler();
	}
}

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels) {
	(void)area; (void)pixels;
	lv_display_flush_ready(display);
}

int main(void) {
	lv_init();
	lv_display_t *display = lv_display_create(128, 128);
	static uint32_t pixels[128 * 16];
	lv_display_set_buffers(display, pixels, NULL, sizeof(pixels), LV_DISPLAY_RENDER_MODE_PARTIAL);
	lv_display_set_flush_cb(display, flush);
	lv_obj_t *ring = download_progress_create(lv_screen_active(), 32);
	assert(lv_obj_is_hidden(ring) && !lv_obj_is_clickable(ring));
	assert(download_progress_percent(1, 0) == DOWNLOAD_PROGRESS_UNKNOWN);
	assert(download_progress_percent(-1, 20) == 0);
	assert(download_progress_percent(1, 4) == 25);
	assert(download_progress_percent(LLONG_MAX, LLONG_MAX) == 99);

	download_progress_set(ring, DOWNLOAD_PROGRESS_UNKNOWN);
	advance(300);
	int angle = lv_arc_get_angle_start(ring);
	assert(angle != 0 && !lv_obj_is_hidden(ring));
	download_progress_set(ring, DOWNLOAD_PROGRESS_UNKNOWN);
	advance(110);
	assert(lv_arc_get_angle_start(ring) != angle);

	download_progress_set(ring, 25);
	advance(300);
	assert(lv_arc_get_angle_start(ring) == 0 && lv_arc_get_angle_end(ring) == 90);
	download_progress_set(ring, 75);
	advance(90);
	assert(lv_arc_get_angle_end(ring) > 90 && lv_arc_get_angle_end(ring) < 270);
	download_progress_set(ring, 75);
	advance(250);
	assert(lv_arc_get_angle_end(ring) == 270);

	download_progress_set(ring, DOWNLOAD_PROGRESS_HIDDEN);
	assert(lv_obj_is_hidden(ring) && !lv_anim_get(ring, NULL));
	download_progress_set(ring, 0);
	assert(!lv_obj_is_hidden(ring) && lv_arc_get_angle_end(ring) == 0);
	download_progress_set(ring, DOWNLOAD_PROGRESS_UNKNOWN);
	lv_screen_load(lv_obj_create(NULL));
	advance(600);
	assert(animpark_is_parked(ring) && !lv_anim_get(ring, NULL));
	lv_obj_delete(ring);
	lv_deinit();
	puts("Download progress: byte bounds, spinning, animated fill, reset and off-screen parking passed.");
}
