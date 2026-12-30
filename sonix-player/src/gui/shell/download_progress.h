#ifndef DOWNLOAD_PROGRESS_H
#define DOWNLOAD_PROGRESS_H

#include "lvgl/lvgl.h"

#define DOWNLOAD_PROGRESS_HIDDEN (-2)
#define DOWNLOAD_PROGRESS_UNKNOWN (-1)

// A non-interactive ring. HIDDEN clears the old transfer, UNKNOWN spins,
// and 0–99 fills clockwise from the top. Completed states use their own icon.
lv_obj_t *download_progress_create(lv_obj_t *parent, int diameter);
void download_progress_set(lv_obj_t *ring, int percent);
int download_progress_percent(long long done, long long total);

#endif
