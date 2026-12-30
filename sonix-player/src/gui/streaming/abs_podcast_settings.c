#include "abs_podcast_settings.h"
#include "src/gui/shell/confirm.h"
#include "src/gui/shell/popover.h"
#include "src/gui/shell/settingsrow.h"
#include "src/system/core/lang.h"
#include "src/system/streaming/abs_episode_auto.h"
#include "src/system/streaming/abs_episode_card.h"

#include <stdio.h>

static void (*change_count)(void *);
static int selected;

static void toggle_played(lv_event_t *e) {
	bool enabled = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
	change_count((void *)(intptr_t)(enabled ? ABS_AUTO_REMOVE_PLAYED : ABS_AUTO_KEEP_PLAYED));
}

static void choose(void *user) {
	int count = (int)(intptr_t)user;
	if (count == selected) return;
	if (!count) { change_count(NULL); return; }
	char text[512];
	snprintf(text, sizeof(text), tr("abs_auto_note"), count);
	confirm_show("abs_auto_latest", text, "download", change_count, user);
}

static void open_menu(lv_event_t *e) {
	static const int counts[] = {0, 1, 3, 5, 10, 20, ABS_LATEST_EPISODE_LIMIT};
	popover_item_t items[7];
	char labels[7][8];
	for (int i = 0; i < 7; i++) {
		snprintf(labels[i], sizeof(labels[i]), "%d", counts[i]);
		items[i] = (popover_item_t){.label = i ? labels[i] : "peq_off", .action = choose,
			.user = (void *)(intptr_t)counts[i], .checked = counts[i] == selected};
	}
	popover_show(lv_event_get_current_target(e), items, 7);
}

void abs_podcast_settings(lv_obj_t *parent, const char *library, void (*apply)(void *)) {
	abs_auth_snapshot_t auth;
	char owner[ABS_ID_MAX];
	abs_auto_rule_t rule;
	change_count = apply;
	bool known = audiobookshelf_browse_credentials(&auth) && abs_episode_owner_cached(&auth, owner) &&
		abs_auto_scope(&rule, &auth, owner, library, abs_download_card_generation());
	selected = known ? rule.keep : ABS_AUTO_DEFAULT_KEEP;
	abs_profiles_snapshot_wipe(&auth);
	settingsrow_heading(parent, "podcast_settings");
	lv_obj_t *value;
	settingsrow_add(parent, "abs_auto_latest", &value, open_menu, NULL);
	if (selected) lv_label_set_text_fmt(value, "%d", selected);
	else lv_label_set_text(value, tr("peq_off"));
	lv_obj_t *toggle;
	settingsrow_toggle(parent, "abs_auto_remove_played", &toggle, toggle_played);
	if (!known || rule.remove_played) lv_obj_add_state(toggle, LV_STATE_CHECKED);
}
