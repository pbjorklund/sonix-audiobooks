#pragma once

#include "src/gui/shell/gui.h"

extern lv_obj_t *downloadqueue_screen;
void downloadqueue_init(gui_config_t *cfg);
void downloadqueue_open(void);
void downloadqueue_add_albums(unsigned sources);
