#pragma once
#include "lvgl.h"
#include "src/system/streaming/abs_download.h"
#include "src/system/streaming/audiobookshelf.h"

void abs_episode_menu(lv_obj_t *button, bool finished, void (*select)(void *), void (*remove_file)(void *));
void abs_episode_subtitle(const abs_episode_row_t *ep, bool show_episode, bool on_card, char *subtitle, size_t subtitle_size);
const char *pod_download_label(abs_download_state_t state);
void abs_episode_action(const abs_episode_row_t *ep, const char *server, const char *owner, lv_obj_t *action, lv_obj_t *ring);
