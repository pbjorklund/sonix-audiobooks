#include "abs_episode_row.h"

#include <stdio.h>
#include <time.h>

#include "src/gui/shell/popover.h"
#include "src/gui/shell/download_progress.h"
#include "src/gui/shell/icons.h"
#include "src/system/core/lang.h"
#include "src/system/core/storage_size.h"
#include "src/system/net/network_ready.h"

void abs_episode_menu(lv_obj_t *button, bool finished, void (*select)(void *), void (*remove_file)(void *)) {
	popover_item_t items[] = {
		{.label = finished ? "podcast_mark_unheard" : "podcast_mark_heard", .action = select},
		{.label = "audiobookshelf_remove_episode_download", .action = remove_file},
		{.label = "details", .action = select, .user = (void *)1},
	};
	popover_show(button, items, 3);
}

void abs_episode_subtitle(const abs_episode_row_t *ep, bool show_episode, bool on_card, char *subtitle, size_t subtitle_size) {
	char date[24] = "";
	if (ep->published_ms > 0) {
		time_t timestamp = (time_t)(ep->published_ms / 1000);
		struct tm tm;
		if ((long long)timestamp == ep->published_ms / 1000 && gmtime_r(&timestamp, &tm))
			strftime(date, sizeof(date), "%Y-%m-%d", &tm);
	}
	char time[24] = "";
	if (ep->duration > 0 && ep->duration < 86400. * 30) {
		long seconds = (long)ep->duration;
		snprintf(time, sizeof(time), "%ld:%02ld", seconds / 60, seconds % 60);
	}
	const char *progress = ep->finished ? tr(show_episode ? "audiobook_finished" : "podcast_filter_heard")
		: ep->in_progress ? tr(show_episode ? "abs_podcast_started" : "podcast_continue_listening") : "";
	const char *local = ep->downloaded ? tr("abs_queue_done") : "";
	char size[24] = "";
	if (ep->disk_bytes && on_card) storage_size_format(ep->disk_bytes, size, sizeof(size));
	const char *fields[] = {progress, local, size, time, date};
	size_t used = 0;
	for (unsigned i = 0; i < sizeof(fields) / sizeof(fields[0]) && used < subtitle_size; i++) {
		if (!*fields[i]) continue;
		used += snprintf(subtitle + used, subtitle_size - used, "%s%s", used ? " · " : "", fields[i]);
	}
}

const char *pod_download_label(abs_download_state_t state) {
	switch (state) {
	case ABS_DL_QUEUED: return "abs_queue_queued";
	case ABS_DL_FETCHING: return "abs_queue_fetching";
	case ABS_DL_DOWNLOADING: return "abs_queue_downloading";
	case ABS_DL_FINALIZING: return "abs_queue_finalizing";
	case ABS_DL_PAUSING: return "abs_queue_stopping";
	case ABS_DL_PAUSED: return "abs_queue_paused";
	case ABS_DL_WAITING_NETWORK: return "abs_queue_waiting_network";
	default: return NULL;
	}
}

void abs_episode_action(const abs_episode_row_t *ep, const char *server, const char *owner, lv_obj_t *action, lv_obj_t *ring) {
	long long done, total;
	abs_download_state_t state = abs_download_episode_status(server, owner, ep->show_id, ep->episode_id, &done, &total);
	bool saved = ep->downloaded; // Checked by the row binder immediately before decoration.
	const char *status = pod_download_label(state);
	int progress = saved ? DOWNLOAD_PROGRESS_HIDDEN : state == ABS_DL_DOWNLOADING ? download_progress_percent(done, total) :
		state == ABS_DL_FINALIZING ? 99 : state == ABS_DL_FETCHING ? DOWNLOAD_PROGRESS_UNKNOWN : DOWNLOAD_PROGRESS_HIDDEN;
	if (!ring && progress != DOWNLOAD_PROGRESS_HIDDEN) lv_obj_center(ring = download_progress_create(action, 28));
	download_progress_set(ring, progress);
	lv_obj_t *icon = lv_obj_get_child(action, 0);
	lv_obj_set_hidden(icon, progress != DOWNLOAD_PROGRESS_HIDDEN);
	if (progress == DOWNLOAD_PROGRESS_HIDDEN) lv_image_set_src(icon, saved ? &icon_ellipsis_vertical : status ? &icon_list_queue : &icon_download);
	lv_obj_set_hidden(action, !saved && !status && !network_ready());
	lv_obj_set_clickable(action, (saved || !status) && owner[0]);
}
