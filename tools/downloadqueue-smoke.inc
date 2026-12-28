# shellcheck shell=bash
# Sourced by tidal-downloads-ui-smoke.sh with its loopback server and disposable card.
if [[ ${1:-} == queue-all ]]; then
    open_tidal_home
    touch "$WORK/queue-all" "$WORK/release-22" "$WORK/release-31" "$WORK/release-32" "$WORK/release-33"
    kept="$CARD/Music/Tidal/Fixture Artist/Fixture Album [21]"
    mkdir -p "$kept"
    cp "$WORK/fixture.flac" "$kept/Existing.flac"
    printf 'Fixture Artist/Fixture Album [21]/Existing.flac\n' >"$CARD/.local/tidal-cache/21.keep"
    printf 'tidal_id=21\nalbum_id=21\n' >"$kept/Existing.flac.tags"
    sqlite3 "$CARD/.local/tidal-saved.db" "CREATE TABLE saved(id TEXT UNIQUE NOT NULL,title TEXT,artist TEXT,cover TEXT,released TEXT,tracks INTEGER); INSERT INTO saved VALUES('32','Local Bulk Bookmark','','','',1);"
    queue_collection() {
        local name=$1 menu_y x y
        click 430 88
        shot "$name-menu"
        menu_y=$(tesseract "$WORK/$name-menu.png" stdout --psm 11 tsv 2>/dev/null |
            awk -F '\t' '$12 == "Download" && $7 > 230 { print int($8+$10/2-50); exit }')
        [[ -n $menu_y ]]
        click 300 "$menu_y"
        shot "$name-confirm"
        assert_label "$name-confirm" 'Download all albums'
        [[ $(grep -c 'GET /.*playbackinfopostpaywall' "$WORK/mock.log" || true) == "$2" ]]
        read -r x y < <(awk '/CONFIRMDUMP ok / {split($(NF-1),x,"="); split($NF,y,"=")} END {if (x[2]) print x[2],y[2]}' "$WORK/player.log")
        click "$x" "$y"
        for ((i=0; i<45; i++)); do
            shot "$name-queued"
            if assert_label "$name-queued" '2 tracks added to downloads'; then return 0; fi
            sleep .2
        done
        return 1
    }
    wait_kept() {
        for ((i=0; i<100; i++)); do [[ ! -s $CARD/.local/tidal-cache/$1.keep ]] || return 0; sleep .1; done
        return 1
    }
    click 180 524
    queue_collection favourites 0
    assert_label favourites-queued 'Unavailable on TIDAL'
    wait_kept 22
    wait_kept 31
    grep -Eq '/users/1/favorites/albums\?.*&offset=50' "$WORK/mock.log"
    sleep 3 # let the modal queued notice dismiss before navigating
    click 43 88
    click 180 309
    queue_collection saved 2
    wait_kept 32
    wait_kept 33
    grep -F 'page%5Bcursor%5D=album%2Bpage' "$WORK/mock.log" >/dev/null
    cmp "$WORK/fixture.flac" "$kept/Existing.flac"
    grep -Fx 'Fixture Artist/Fixture Album [21]/Existing.flac' "$CARD/.local/tidal-cache/21.keep" >/dev/null
    ! grep -Eq 'GET /tracks/21/playbackinfopostpaywall|"(POST|DELETE) /userCollection' "$WORK/mock.log"
    printf 'TIDAL queued missing tracks across all Favourite and Saved pages and preserved existing audio.\n'
    exit 0
fi

# Seed the real schema with paused book and episode jobs before reopening the card.
kill "$PLAYER"
wait "$PLAYER" || true
PLAYER=''
db=$CARD/.local/audiobookshelf-downloads.db
sqlite3 "$db" <<'SQL'
INSERT INTO download_job (kind,server,item_id,episode_id,title,state,seq) VALUES
    ('book','http://127.0.0.1','book1','','Shared book','PAUSED',1),
    ('podcastEpisode','http://127.0.0.1','show1','ep1','Shared episode','PAUSED',2),
    ('book','http://127.0.0.1','old','','Finished book','DONE',3);
SQL
if [[ ${1:-} == native ]]; then
    printf '\n[podcast]\napi_base = http://127.0.0.1:%s\n' "$(<"$WORK/port")" >>"$WORK/config.ini"
    printf '\n[podcast]\napi_key=fixture\napi_secret=fixture\n' >>"$WORK/keys.ini"
    sqlite3 "$CARD/.local/podcast.db" "INSERT INTO PODCAST_SUBS(id,title,author,image,followed_at,url,episodes) VALUES(71,'Local feed','Fixture','',1,'',3);"
    start_player
    click 356 160
    click 355 445
    shot native-home
    assert_label native-home 'Local feed'
    click 158 235
    shot native-episodes
    assert_label native-episodes 'Native episode 71'
    xdotool mousemove --window "$WINDOW" 167 370 mousedown 1
    sleep .9
    xdotool mouseup 1
    click 173 480
    click 173 586
    shot native-selection
    click 420 738
    shot native-queue
    assert_label native-queue 'Download queue'
    [[ -e $WORK/active-71 ]]
    click 333 176
    shot native-only
    assert_label native-queue 'Shared episode'
    assert_label native-only 'Native episode 72'
    click 188 375
    shot native-menu
    assert_label native-menu 'Clear podcast queue'
    click 145 493 # Cancel the second episode before it starts.
    shot native-two
    assert_label native-two 'Native episode 73'
    if assert_label native-two 'Native episode 72'; then exit 1; fi
    click 188 255
    click 145 373 # Cancel the active episode, not the remaining queue.
    for ((i=0;i<80;i++)); do [[ ! -e $WORK/active-73 ]] || break; sleep .1; done
    shot native-next
    [[ -e $WORK/active-73 && ! -e $WORK/active-72 ]]
    touch "$WORK/release-73"
    folder="$CARD/Podcast/Local feed"
    for ((i=0;i<80;i++)); do [[ ! -s "$folder/Native episode 73.flac.tags" ]] || break; sleep .1; done
    cmp "$folder/Native episode 73.flac" "$WORK/fixture.flac"
    grep -Fx 'feed_author=Fixture' "$folder/Native episode 73.flac.tags" >/dev/null
    [[ ! -e "$folder/Native episode 71.flac" && ! -e "$folder/Native episode 72.flac" ]]
    [[ -z $(find "$folder" -name '*.part' -print -quit) ]]
    [[ $(sqlite3 "$db" "SELECT count(*) FROM download_job WHERE state='PAUSED'") == 2 ]]
    printf 'Native Podcasts: cancelled one queued and one active episode, saved the next and preserved ABS jobs.\n'
    exit 0
fi
touch "$WORK/queue-all"
# The CD copy has a track URL. The 24-bit copy outside Music/Tidal has
# no URL, but the folder identifies the edition. A conflicting ID must lose.
imports="$CARD/Music/Tidal/Imported/Renamed folder"
external="$CARD/Music/Collection/Second [33]"
wrong="$CARD/Music/Tidal/Fixture Artist/Fixture Album/02 - Fixture Artist - Fixture Track 22.flac"
mkdir -p "$imports" "$external" "$(dirname "$wrong")"
ffmpeg -nostdin -v error -i "$WORK/fixture.flac" -ar 44100 -sample_fmt s16 \
    -metadata 'album=Fixture Album' -metadata track=3 -metadata 'URL=https://tidal.com/browse/track/61' "$imports/61.flac"
ffmpeg -nostdin -v error -f lavfi -i 'sine=duration=4' -ar 96000 -sample_fmt s32 \
    -metadata 'album=Bulk Album 33' -metadata track=2 -metadata 'artist=Fixture Artist' \
    -metadata 'title=Fixture Track 62' "$external/62.flac"
for id in 61 62; do
    printf '!Old folder/missing.flac\n' >"$CARD/.local/tidal-cache/$id.keep"
done
ffmpeg -nostdin -v error -i "$WORK/fixture.flac" -metadata 'album=Fixture Album' -metadata track=2 \
    -metadata 'URL=https://tidal.com/browse/track/500' "$wrong"
sha256sum "$imports/61.flac" "$external/62.flac" "$wrong" >"$WORK/originals.sha256"
sqlite3 "$CARD/.local/tidal-saved.db" "CREATE TABLE saved(id TEXT UNIQUE NOT NULL,title TEXT,artist TEXT,cover TEXT,released TEXT,tracks INTEGER); INSERT INTO saved VALUES('32','Local Bookmark','','','',1);"
start_player
sleep .8
# Build the index through Music, not by inserting the expected matches.
click 125 220
click 437 88
shot music-settings
assert_label music-settings 'Scan options'
click 180 215
shot scan-options
assert_label scan-options 'Scan music library'
click 180 185
shot scan-folders
assert_label scan-folders 'Choose the folders'
click 345 530
for ((i=0;i<60;i++)); do
    indexed=$(sqlite3 -readonly -cmd '.timeout 1000' "$CARD/.local/library.db" "
        SELECT count(*) FROM media_table
        WHERE (album='Fixture Album' AND dis_id=3 AND bit=16 AND sample_rate=44100)
           OR (album='Bulk Album 33' AND dis_id=2 AND bit=24 AND sample_rate=96000)")
    [[ $indexed != 2 ]] || break
    sleep .1
done
shot music-scanned
[[ $indexed == 2 ]]
assert_label music-scanned 'tracks found'
click 240 733
click 43 88
click 125 690
shot more
click 120 448
shot transfers
assert_label transfers 'Shared book'
assert_label transfers 'Shared episode'
click 200 235
shot quality-options
click 210 520
grep -Eq '^download_quality *= *3$' "$WORK/config.ini"
confirm_action() {
    local x y
    read -r x y < <(awk '/CONFIRMDUMP ok / {split($(NF-1),x,"="); split($NF,y,"=")} END {if (x[2]) print x[2],y[2]}' "$WORK/player.log")
    click "$x" "$y"
}
click 200 388
shot queue-both
confirm_action
for ((i=0;i<60;i++)); do [[ ! -e $WORK/active-21 ]] || break; sleep .1; done
[[ -e $WORK/active-21 ]]
grep -q 'audioquality=HI_RES_LOSSLESS' "$WORK/mock.log"
shot high-active
assert_label high-active 'Hi-res'
assert_label high-active 'Fixture Track 21'
click 300 316
shot cancel-confirm
confirm_action
shot cancelled
assert_label cancelled 'Shared book'
assert_label cancelled 'Shared episode'
[[ ! -e $CARD/.local/tidal-cache/21.keep ]]
[[ ! -e $CARD/.local/tidal-cache/21.download.flac ]]
click 200 235
click 210 455
grep -Eq '^download_quality *= *2$' "$WORK/config.ini"
click 80 315
shot paused
# A late page from a cancelled collection must not refill the queue.
touch "$WORK/hold-favourites"
click 200 388
confirm_action
for ((i=0;i<60;i++)); do [[ ! -e $WORK/favourites-refresh-started ]] || break; sleep .1; done
[[ -e $WORK/favourites-refresh-started ]]
click 300 316
confirm_action
rm "$WORK/hold-favourites"
touch "$WORK/fail-page-once" "$WORK/extra-status"
click 200 388
confirm_action
for ((i=0;i<30;i++)); do
    shot prepared
    if assert_label prepared '5 tracks added'; then break; fi
    sleep .2
done
[[ ! -e $WORK/fail-page-once ]]
assert_label prepared 'Unavailable on TIDAL'
assert_label prepared 'Albums: 1'
assert_label prepared 'Tracks: 1'
assert_label prepared 'Albums with no tracks: 1'
if assert_label prepared 'Some albums could not be queued'; then exit 1; fi
assert_label prepared 'Paused'
assert_label prepared '5 tracks added'
assert_label prepared 'Linked 2 tracks'
assert_label prepared 'CD (FLAC 16/44)'
grep -Fx '!Imported/Renamed folder/61.flac' "$CARD/.local/tidal-cache/61.keep"
grep -Fx '!/Collection/Second [33]/62.flac' "$CARD/.local/tidal-cache/62.keep"
[[ ! -e $external/62.flac.tags ]]
for id in 61 62; do
    grep -Fx "tidal_id=$id" "$CARD/.local/tidal-cache/$id.link.tags"
    [[ ! -e $imports/$id.flac.tags ]]
done
[[ $(ffprobe -v error -select_streams a:0 -show_entries stream=codec_name,sample_rate,bits_per_raw_sample -of csv=p=0 "$external/62.flac") == flac,96000,24 ]]
[[ $(grep -c 'playbackinfopostpaywall' "$WORK/mock.log") == 1 ]]
[[ $(grep -c 'GET /albums/21/tracks?' "$WORK/mock.log") == 2 ]]
# A failed Favourite list must be identified, without suppressing a Saved retry.
touch "$WORK/reject-favourites" "$WORK/fail-cursor-once"
click 200 388
confirm_action
for ((i=0;i<30;i++)); do
    shot partial
    if assert_label partial 'HTTP 503'; then break; fi
    sleep .2
done
assert_label partial 'Favourite albums'
assert_label partial 'HTTP 503'
assert_label partial '3 saved'
[[ ! -e $WORK/fail-cursor-once ]]
rm "$WORK/reject-favourites"
click 200 388
confirm_action
for ((i=0;i<30;i++)); do
    shot refilled
    if assert_label refilled '0 tracks added'; then break; fi
    sleep .2
done
assert_label refilled '0 tracks added'
assert_label refilled '5 favourite'
if assert_label refilled 'Some albums could not be queued'; then exit 1; fi
[[ $(grep -c 'playbackinfopostpaywall' "$WORK/mock.log") == 1 ]]
click 242 177
shot shelf-only
assert_label shelf-only 'Shared book'
click 200 251
shot shelf-menu
click 200 498
shot shelf-cancelled
[[ $(sqlite3 "$db" "SELECT state FROM download_job WHERE item_id='book1'") == CANCELLED ]]
[[ $(sqlite3 "$db" "SELECT state FROM download_job WHERE episode_id='ep1'") == PAUSED ]]
click 132 177
shot tidal-only
click 80 315
touch "$WORK/release-21" "$WORK/release-22" "$WORK/release-31" "$WORK/release-32" "$WORK/release-33"
for ((i=0;i<120;i++)); do [[ ! -s $CARD/.local/tidal-cache/32.keep ]] || break; sleep .1; done
shot finished
for id in 21 22 31 32 33; do
    marker=$CARD/.local/tidal-cache/$id.keep
    [[ -s $marker ]]
    file="$CARD/Music/Tidal/$(<"$marker")"
    grep -qx 'download_quality=2' "$file.tags"
    [[ $(ffprobe -v error -select_streams a:0 -show_entries stream=codec_name,sample_rate,bits_per_raw_sample -of csv=p=0 "$file") == flac,44100,16 ]]
    grep -Eq "GET /tracks/$id/playbackinfopostpaywall.*audioquality=LOSSLESS" "$WORK/mock.log"
done
[[ $(grep -c 'playbackinfopostpaywall' "$WORK/mock.log") == 6 ]]
if grep -Eq 'GET /(tracks/(61|62)/|audio/(61|62))' "$WORK/mock.log"; then exit 1; fi
sha256sum -c "$WORK/originals.sha256"
# The completion toast consumes taps until it closes.
for ((i=0;i<15;i++)); do
    shot drained
    if assert_label drained 'No downloads yet' && ! assert_label drained 'Tidal downloads'; then break; fi
    sleep .2
done
assert_label drained 'No downloads yet'
click 43 88
shot back-from-queue
assert_label back-from-queue Wireless
xdotool mousemove --window "$WINDOW" 242 6 mousedown 1
for y in 67 138 204 274 378 472 560 658 765; do
    xdotool mousemove --window "$WINDOW" 242 "$y"
    sleep .06
done
xdotool mouseup 1
sleep .6
shot quickpanel
click 423 347
shot quick-queue
assert_label quick-queue 'Shared episode'
assert_label quick-queue 'Download queue'
printf 'Download queue: cancelled Hi-res, restarted both album lists on CD, retained ABS work, and opened from Control centre.\n'
