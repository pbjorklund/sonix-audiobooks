#!/usr/bin/env bash
# Sourced by the podcast simulator on the library page, using only its disposable card.
queue_db=$CARD/.local/audiobookshelf-downloads.db
auto_query() { sqlite3 -readonly -cmd '.timeout 3000' "$queue_db" "$1"; }
auto_done() {
    [[ $(auto_query "SELECT episode_id FROM DOWNLOAD_JOB WHERE state='DONE' ORDER BY id DESC LIMIT 1") == "$1" ]] &&
        [[ $(find "$CARD/Podcast/ABS" -name .abs-episode | wc -l) == 1 ]] &&
        grep -qx "episode=$1" "$CARD/Podcast/ABS"/*/*/*/.abs-episode
}
auto_settings() { [[ $(auto_query 'SELECT keep,remove_played FROM PODCAST_RULE') == "$1" ]]; }
# The manual transfer and preload suites deliberately exercise explicit Off.
if [[ ${SONIX_PODCAST_SMOKE_AUTO:-0} == 0 ]]; then
    click 240 570 .4
    click 205 96 .5
    wait_for 'manual downloads only' auto_settings '0|1'
    click 240 88 .3
    return
fi

grep_label library 'Auto-download latest' || fail 'missing auto-download setting'
grep_label library 'Remove played episodes' || fail 'missing played setting'
if [[ $SONIX_PODCAST_SMOKE_AUTO =~ ^(played|finish|remote)$ ]]; then
    click 250 308
    wait_for 'first automatic download' auto_done pod41-ep-001
    auto_settings '5|1' || fail 'wrong defaults on first browse'
    marker=$(find "$CARD/Podcast/ABS" -name .abs-episode -print -quit)
    audio="${marker%/*}/$(awk -F= '$1=="audio" {print $2}' "$marker")"
    [[ -s $audio ]] || fail 'automatic copy missing'
    if [[ $SONIX_PODCAST_SMOKE_AUTO == remote ]]; then
        set_phone_progress 36 true
        click 43 88
        click 250 416
        wait_for 'phone finish synced' episode_complete
        wait_for 'synced automatic file removed' test ! -e "$audio"
        [[ ! -e $marker ]] || fail 'stale episode manifest after sync'
        printf 'Phone completion removed the automatic copy and kept progress.\n'
        return
    fi
    click 230 282
    shot auto-mark-menu
    grep_label auto-mark-menu 'Play local copy' || fail 'episode details missing'
    grep_label auto-mark-menu 'Mark as heard' || fail 'missing mark as heard'
    if [[ $SONIX_PODCAST_SMOKE_AUTO == finish ]]; then
        click 250 386
        wait_for 'local playback' grep -Eq 'play requested .*Podcast/ABS/' "$WORK/first.log"
        xdotool mousemove --window "$WINDOW" 164 608 mousedown 1
        for x in 220 270 320 370 430; do
            xdotool mousemove --window "$WINDOW" "$x" 608
            sleep .08
        done
        xdotool mouseup 1
        wait_for 'natural finish' episode_complete
        wait_for 'completed automatic file removed' test ! -e "$audio"
        printf 'Natural completion removed the automatic copy and kept progress.\n'
        return
    fi
    click 235 280
    wait_for 'heard automatic file removed' test ! -e "$audio"
    [[ ! -e $marker ]] || fail 'stale episode manifest'
    episode_complete || fail 'finish checkpoint lost'
    click 43 88
    click 43 88
    touch "$WORK/media/latest-archive"
    click 250 308
    newest_five() {
        [[ $(find "$CARD/Podcast/ABS" -name .abs-episode | wc -l) == 5 ]] &&
            [[ $(auto_query "SELECT group_concat(episode_id) FROM (SELECT episode_id FROM DOWNLOAD_JOB WHERE state='DONE' ORDER BY id)") == pod41-ep-001,pod41-ep-041,pod41-ep-040,pod41-ep-039,pod41-ep-038,pod41-ep-037 ]]
    }
    wait_for 'five latest saved by default' newest_five
    printf 'Default settings kept five newest episodes and removed the heard copy without losing progress.\n'
    return
fi
click 412 682
wait_for 'keep played' auto_settings '5|0'
click 240 88 .3
click 240 570
shot counts
click 205 158
shot auto-confirm
grep_label auto-confirm 'Manual downloads' || fail 'missing automatic rotation warning'
read -r x y < <(awk '/CONFIRMDUMP ok / {split($(NF-1),x,"="); split($NF,y,"="); print x[2],y[2]; exit}' "$WORK/first.log")
click "$x" "$y"
wait_for 'first automatic download' auto_done pod41-ep-001
auto_settings '1|0' || fail 'changing count lost the played setting'
click 240 88 .3
# The server now reports its full archive. Only the newest episode should replace 001.
touch "$WORK/media/latest-archive"
click 250 308
wait_for 'latest episode replaced previous download' auto_done pod41-ep-041
click 43 88
click 250 200
click 250 393 1
shot auto-show
grep_label auto-show 'Play next' || fail 'missing playback direction'
latest_reads() { grep -cF 'GET /api/libraries/lib-pod-2/recent-episodes?limit=1&page=0 ' "$WORK/progress.requests"; }
before=$(latest_reads)
checked_again() { [[ $(latest_reads) -gt $before ]]; }
click 125 228
wait_for 'oldest episode streamed' request 'GET /api/items/pod-41/file/258638762231958 '
wait_for 'oldest decoder opened' grep -q 'PCM open on' "$WORK/first.log"
wait_for 'latest checked during playback' checked_again
[[ $(auto_query 'SELECT group_concat(episode_id) FROM (SELECT episode_id FROM DOWNLOAD_JOB ORDER BY id)') == pod41-ep-001,pod41-ep-041 ]] || fail 'Oldest changed download direction'
auto_done pod41-ep-041 || fail 'Oldest evicted the newest episode'
printf 'Audiobookshelf auto-download: newest episode rotated on discovery and stayed saved during oldest-first playback.\n'
