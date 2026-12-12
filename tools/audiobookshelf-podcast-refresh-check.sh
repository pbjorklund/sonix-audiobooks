#!/usr/bin/env bash
# Sourced by the podcast smoke harness with the show list or Latest open.
# shellcheck disable=SC2154
mark_phone_finished() {
    PORT="$PORT" TOKEN="$TOKEN" python3 - <<'PY'
import os
from urllib.request import Request, urlopen
url = f"http://127.0.0.1:{os.environ['PORT']}/api/me/progress/pod-41/pod41-ep-001"
with urlopen(Request(url, method='PATCH', data=b'{"currentTime":36,"duration":36,"isFinished":true}', headers={
    'Authorization': 'Bearer ' + os.environ['TOKEN'], 'Content-Type': 'application/json'})) as response:
    assert response.status in (200, 204)
PY
}
refresh_podcast_list() {
    click 430 88 .5
    shot podcast-actions
    local y
    y=$(tesseract "$WORK/podcast-actions.png" stdout --psm 11 tsv 2>/dev/null | awk -F '\t' \
        '$12 == "Refresh" { print int($8+$10/2-50); exit }')
    [[ -n $y ]] || fail 'podcast actions did not offer Refresh'
    click 300 "$y" 1
}
retained_episode() {
    find "$CARD/Podcast/ABS" -name .abs-episode -exec grep -lFx "episode=$1" {} + 2>/dev/null | grep .
}
if [[ ${SONIX_PODCAST_SMOKE_FINISH:-0} == local || ${SONIX_PODCAST_SMOKE_FINISH:-0} == mark ]]; then
    click 426 314 .5
    wait_for 'local copy' retained_episode pod41-ep-001
    marker=$(retained_episode pod41-ep-001)
    audio="${marker%/*}/$(awk -F= '$1=="audio" {print $2}' "$marker")"
    [[ -s $audio ]] || fail 'fixture was not downloaded'
    if [[ $SONIX_PODCAST_SMOKE_FINISH == mark ]]; then
        sleep 1
        click 426 314 .5
        shot mark-menu
        grep_label mark-menu 'Mark as heard' || fail 'download menu did not offer Mark as heard'
        click 300 380 1
        shot marked-list
        if grep_label marked-list 'Episode 001'; then fail 'marked episode remained in To hear'; fi
        grep_label marked-list 'To hear' || fail 'marking left Latest'
    else
        click 250 282 1.2
        click 250 386 1.2
        wait_for 'local playback' grep -Eq 'play requested .*Podcast/ABS/' "$WORK/first.log"
        xdotool mousemove --window "$WINDOW" 164 608 mousedown 1
        for x in 220 270 320 370 430; do
            xdotool mousemove --window "$WINDOW" "$x" 608
            sleep .08
        done
        xdotool mouseup 1
    fi
    heard_checkpoint() {
        [[ $(sqlite3 -cmd '.timeout 500' "$DB" "SELECT finished FROM ABS_EPISODE_PROGRESS WHERE episode='pod41-ep-001'") == 1 ]]
    }
    wait_for 'finished checkpoint' heard_checkpoint
    [[ -s $audio && -s $marker ]] || fail 'completion deleted the download'
    printf 'Podcast %s retained local audio and the finish checkpoint.\n' "$SONIX_PODCAST_SMOKE_FINISH"
elif [[ ${SONIX_PODCAST_SMOKE_SHOW_REFRESH:-0} == 1 ]]; then
    click 250 393 1
    wait_for 'show episode list' request 'GET /api/items/pod-41?expanded=1 '
    shot show-before-refresh
    grep_label show-before-refresh 'Episode 001' || fail 'show did not render the unfinished episode'
    mark_phone_finished
    refresh_podcast_list
    shot show-refreshed
    grep_label show-refreshed 'Episode 001' || fail 'refreshed show lost the episode'
    [[ $(grep -cF 'GET /api/items/pod-41?expanded=1 ' "$WORK/progress.requests") == 2 ]] || fail 'Refresh did not refetch the open show'
    click_show_control Unplayed
    shot show-finished-only
    grep_label show-finished-only 'Episode 001' || fail 'refreshed show still treated the phone-completed episode as unplayed'
    touch "$WORK/media/omit-podcast-progress"
    refresh_podcast_list
    shot show-refresh-failed
    ffmpeg -v error -i "$WORK/show-refresh-failed.png" -vf 'crop=420:70:90:415,scale=iw*2:ih*2' \
        -frames:v 1 -f image2pipe -c:v png - | tesseract stdin stdout --psm 7 2>/dev/null | grep -F 'request failed' ||
        fail 'missing progress did not report a refresh failure'
    click 43 676
    shot show-after-failure
    grep_label show-after-failure 'Episode 001' || fail 'failed refresh discarded the previous completion state'
    printf 'Podcast show refresh displayed phone completion and retained it on failure.\n'
else
    shot latest-unheard
    grep_label latest-unheard 'Episode 001' || fail 'Latest To hear did not render the unfinished episode'
    click 426 314 .5
    wait_for 'local copy' retained_episode pod41-ep-001
    played_marker=$(retained_episode pod41-ep-001)
    played_audio="${played_marker%/*}/$(awk -F= '$1=="audio" {print $2}' "$played_marker")"
    [[ -s $played_audio ]] || fail 'fixture was not downloaded'
    mark_phone_finished
    click 43 88 .6
    shot podcasts-home
    grep_label podcasts-home Refresh || fail 'Podcast home did not offer Refresh'
    click 250 416 1.2
    sleep 3 # allow the sync notice to dismiss before reopening Latest
    click 250 307 1
    [[ -s $played_marker && -s $played_audio ]] || fail 'sync deleted the download'
    [[ $(sqlite3 -cmd '.timeout 500' "$DB" "SELECT finished FROM ABS_EPISODE_PROGRESS WHERE episode='pod41-ep-001'") == 1 ]] ||
        fail 'refresh did not persist the synced heard state'
    shot latest-refreshed
    if grep_label latest-refreshed 'Episode 001'; then fail 'Refresh did not remove the phone-completed episode from To hear'; fi
    click 180 195 .5
    shot latest-filter-menu
    click 220 359 1
    wait_for 'heard episode loaded outside the recent-unheard endpoint' request 'GET /api/podcasts/pod-41/episode/pod41-ep-001 '
    shot latest-heard
    grep_label latest-heard 'Episode 001' || fail 'Latest Heard did not render the completed episode'
    click 426 314 .5
    shot download-actions
    grep_label download-actions 'Delete download' || fail 'download action menu missing'
    click 300 440 .6
    shot delete-dialog
    wait_for 'delete confirmation' grep -q 'CONFIRMDUMP ok ' "$WORK/first.log"
    read -r x y < <(awk '/CONFIRMDUMP ok / {split($(NF-1),x,"="); split($NF,y,"="); print x[2],y[2]}' "$WORK/first.log")
    [[ -s $played_audio ]] || fail 'deleted without confirmation'
    click "$x" "$y" 1
    [[ ! -e $played_audio && ! -e $played_marker ]] || fail 'explicit deletion failed'
    [[ $(sqlite3 "$DB" "SELECT finished FROM ABS_EPISODE_PROGRESS WHERE episode='pod41-ep-001'") == 1 ]] || fail 'deletion lost progress'
    click 180 195 .5
    click 220 289 1
    shot latest-unheard-after-mark
    unheard_text=$(tesseract "$WORK/latest-unheard-after-mark.png" stdout 2>/dev/null)
    [[ $unheard_text == *'To hear'* && $unheard_text != *'Episode 001'* ]] ||
        fail 'Latest To hear did not exclude the completed episode'
    printf 'Podcast home Refresh kept the download and updated its heard state.\n'
fi
