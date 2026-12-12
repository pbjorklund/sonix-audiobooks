# Sourced by the podcast smoke with one active and one queued transfer.
queue_db="$CARD/.local/audiobookshelf-downloads.db"
episodes_queued() {
    [[ $(sqlite3 -cmd '.timeout 500' "$queue_db" "select count(*) from DOWNLOAD_JOB where kind='podcastEpisode'") == "$1" ]]
}
confirm_click() {
    local x y
    read -r x y < <(awk -v button="$1" '/CONFIRMDUMP/ && $(NF-2) == button {
        split($(NF-1),x,"="); split($NF,y,"="); last=x[2] " " y[2]
    } END { if (last) print last }' "$WORK/first.log")
    click "$x" "$y" .6
}
click 43 88 .6
click 43 88 .6
click 250 418 1
click 250 204 1
shot queue-before-clear
grep_label queue-before-clear 'Clear podcast queue' || fail 'podcast queue has no clear action'
click 250 198 .5
shot queue-clear-confirm
grep_label queue-clear-confirm 'Cancel queued podcast' || fail 'clear queue did not require confirmation'
confirm_click cancel
episodes_queued 2 || fail 'canceling confirmation changed the queue'
click 250 198 .5
confirm_click ok
wait_for 'active and queued transfers removed' episodes_queued 0
sleep .5
shot queue-after-clear
grep_label queue-after-clear 'No downloads yet' || fail 'empty queue not shown after clearing'
printf 'Podcast queue clear preserved both jobs on Cancel and cleared active and pending transfers on confirmation.
'
