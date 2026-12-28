#!/usr/bin/env bash
# Sourced by the podcast smoke with Latest open on a 60-episode, four-show library.
queue_db="$CARD/.local/audiobookshelf-downloads.db"
latest_bottom() {
    local i y
    for ((i = 0; i < $1; i++)); do
        xdotool mousemove --window "$WINDOW" 280 700 mousedown 1
        for y in 600 500 400 300 200; do
            xdotool mousemove --window "$WINDOW" 280 "$y"
            sleep .05
        done
        xdotool mouseup 1
        sleep .4
    done
    shot "$2"
}
latest_confirm() {
    local x y
    click 430 88 .5
    click 300 235 .6
    shot latest-confirm
    grep_label latest-confirm '50 newest' || fail 'Latest confirmation did not explain the 50-episode limit'
    read -r x y < <(awk '/CONFIRMDUMP ok / {split($(NF-1),x,"="); split($NF,y,"="); print x[2],y[2]; exit}' "$WORK/first.log")
    click "$x" "$y" .2
}
latest_notice() {
    shot "$1"
    grep_label "$1" "$2"
}
latest_saved() {
    [[ $(find "$CARD/Podcast/ABS" -name .abs-episode | wc -l) == 50 ]] &&
        [[ $(sqlite3 -readonly -cmd '.timeout 500' "$queue_db" "SELECT count(*) FROM DOWNLOAD_JOB WHERE state='DONE'") == 50 ]]
}
latest_repeated() {
    [[ $(grep -cF 'recent-episodes?limit=10&page=4 ' "$WORK/progress.requests") == 3 ]]
}
latest_bottom 10 latest-first-end
grep_label latest-first-end 'Next page' || fail 'Latest hid the second page'
click 220 735 1
wait_for 'episodes 41 to 50' request 'GET /api/libraries/lib-pod-2/recent-episodes?limit=10&page=4 '
latest_bottom 3 latest-final-end
grep_label latest-final-end 'Previous page' || fail 'Latest lost the way back to page one'
if grep_label latest-final-end 'Next page'; then fail 'Latest offered a third page'; fi
latest_confirm
# On a fast card the enqueue notice can still cover the menu after all 50
# files are saved. Dismiss it on the inert title before opening the menu again.
wait_for '50 episodes queued' latest_notice latest-queued 'Episodes queued: 50'
click 240 88 .2
wait_for '50 downloaded episodes' latest_saved
latest_confirm
wait_for 'repeat Latest request' latest_repeated
wait_for 'no new episodes after repeat' latest_notice latest-repeat 'No new episodes'
python3 - "$queue_db" "$WORK/progress.requests" <<'PY'
import sqlite3, sys
from pathlib import Path

with sqlite3.connect(Path(sys.argv[1]).as_uri() + '?mode=ro', uri=True) as db:
    rows = db.execute('SELECT item_id, episode_id, state FROM DOWNLOAD_JOB ORDER BY id').fetchall()
assert len(rows) == 50 and all(state == 'DONE' for _, _, state in rows), rows
assert len({show for show, _, _ in rows}) == 4
assert [rows[i][1] for i in (0, 39, 40, 49)] == ['pod41-ep-041', 'podtalk3-ep-006', 'pod41-ep-005', 'podtalk2-ep-003']
pages = [line.split()[1].split('?')[1] for line in Path(sys.argv[2]).read_text().splitlines() if '/recent-episodes?' in line]
assert pages == ['limit=40&page=0', 'limit=10&page=4'] * 3, pages
PY
printf 'Latest browsed and saved the newest 50 episodes across four shows. Repeating the action added none.\n'
