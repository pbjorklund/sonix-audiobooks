#include "download_progress.h"

#include "animpark.h"
#include "theme.h"

#define FILL_MS 180
#define SPIN_MS 1200
#define SPIN_ARC 70

static lv_style_t track_style, fill_style;
static bool styles_ready;

static void refresh_colors(void) {
	lv_style_set_arc_color(&track_style, theme()->surface_pressed);
	lv_style_set_arc_color(&fill_style, theme()->accent);
	lv_obj_report_style_change(&track_style);
	lv_obj_report_style_change(&fill_style);
}

int download_progress_percent(long long done, long long total) {
	if (total <= 0) return DOWNLOAD_PROGRESS_UNKNOWN;
	if (done <= 0) return 0;
	if (done >= total) return 99;
	int percent = (int)(100.0 * done / total);
	return percent > 99 ? 99 : percent;
}

static void paint_fill(void *obj, int32_t end) { lv_arc_set_angles(obj, 0, end); }
static void paint_spin(void *obj, int32_t start) { lv_arc_set_angles(obj, start % 360, (start % 360) + SPIN_ARC); }
static void park(lv_obj_t *ring) { lv_anim_delete(ring, NULL); }

static void unpark(lv_obj_t *ring) {
	int percent = *(int *)lv_obj_get_user_data(ring);
	if (percent == DOWNLOAD_PROGRESS_HIDDEN) return;
	bool spin = percent == DOWNLOAD_PROGRESS_UNKNOWN;
	int from = spin ? lv_arc_get_angle_start(ring) : lv_arc_get_angle_end(ring);
	int to = spin ? from + 360 : percent * 360 / 100;
	if (from == to) return;
	lv_anim_t anim;
	lv_anim_init(&anim);
	lv_anim_set_var(&anim, ring);
	lv_anim_set_exec_cb(&anim, spin ? paint_spin : paint_fill);
	lv_anim_set_values(&anim, from, to);
	lv_anim_set_duration(&anim, spin ? SPIN_MS : FILL_MS);
	if (spin) lv_anim_set_repeat_count(&anim, LV_ANIM_REPEAT_INFINITE);
	lv_anim_start(&anim);
}

static void delete_state(lv_event_t *event) { lv_free(lv_event_get_user_data(event)); }

lv_obj_t *download_progress_create(lv_obj_t *parent, int diameter) {
	if (!styles_ready) {
		lv_style_init(&track_style);
		lv_style_init(&fill_style);
		refresh_colors();
		theme_register_refresh(refresh_colors);
		styles_ready = true;
	}
	int *state = lv_malloc(sizeof(*state));
	LV_ASSERT_MALLOC(state);
	*state = DOWNLOAD_PROGRESS_HIDDEN;
	lv_obj_t *ring = lv_arc_create(parent);
	lv_obj_remove_style_all(ring);
	lv_obj_set_size(ring, diameter, diameter);
	lv_obj_set_user_data(ring, state);
	lv_obj_add_event_cb(ring, delete_state, LV_EVENT_DELETE, state);
	lv_obj_set_clickable(ring, false);
	lv_obj_set_scrollable(ring, false);
	lv_obj_set_event_bubble(ring, true);
	lv_obj_add_style(ring, &track_style, LV_PART_MAIN);
	lv_obj_add_style(ring, &fill_style, LV_PART_INDICATOR);
	lv_obj_set_style_arc_width(ring, diameter >= 40 ? 5 : 4, LV_PART_MAIN);
	lv_obj_set_style_arc_width(ring, diameter >= 40 ? 5 : 4, LV_PART_INDICATOR);
	lv_obj_set_style_arc_rounded(ring, true, LV_PART_INDICATOR);
	lv_arc_set_rotation(ring, 270);
	lv_arc_set_bg_angles(ring, 0, 360);
	paint_fill(ring, 0);
	lv_obj_set_hidden(ring, true);
	return ring;
}

void download_progress_set(lv_obj_t *ring, int percent) {
	if (!ring) return;
	int *state = lv_obj_get_user_data(ring);
	if (percent >= 100) percent = 99;
	if (percent < DOWNLOAD_PROGRESS_HIDDEN) percent = DOWNLOAD_PROGRESS_HIDDEN;
	if (*state == percent) return;
	int old = *state;
	*state = percent;
	park(ring);
	lv_obj_set_hidden(ring, percent == DOWNLOAD_PROGRESS_HIDDEN);
	if (percent == DOWNLOAD_PROGRESS_UNKNOWN) paint_spin(ring, 0);
	else if (percent == DOWNLOAD_PROGRESS_HIDDEN || old < 0) paint_fill(ring, 0);
	if (percent != DOWNLOAD_PROGRESS_HIDDEN) {
		animpark_watch(ring, park, unpark);
		if (!animpark_is_parked(ring)) unpark(ring);
	}
}
