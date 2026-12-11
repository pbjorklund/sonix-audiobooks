# Sourced by tidal-downloads-ui-smoke.sh with the offline card fixture.
printf '!Fixture/Album-21/Second.mp3
' >"$CARD/.local/tidal-cache/25.keep"
cp "$CARD/Music/Tidal/Fixture/Album-21/Second.mp3.tags" "$CARD/.local/tidal-cache/25.link.tags"
# More tracks than the UI returns in one page.
album="$CARD/Music/Tidal/Fixture/Album-21"
cache="$CARD/.local/tidal-cache"
for id in {100..150}; do
    cp "$album/Track.mp3" "$album/$id.mp3"
    printf 'title=Track %s\nartist=Fixture\nalbum=Album 21\nalbum_id=21\ntidal_id=%s\ntrack=%s\n' "$id" "$id" "$id" >"$album/$id.mp3.tags"
    printf 'Fixture/Album-21/%s.mp3\n' "$id" >"$cache/$id.keep"
done
remove_album() {
    shot "$1-menu"
    local y x
    y=$(tesseract "$WORK/$1-menu.png" stdout --psm 11 tsv 2>/dev/null |
        awk -F '	' '$12 == "Delete" && $7 > 230 { print int($8+$10/2-50); exit }')
    [[ -n $y ]]
    click 300 "$y"
    shot "$1-confirm"
    assert_label "$1-confirm" 'Delete the audio files'
    assert_label "$1-confirm" 'including linked'
    read -r x y < <(awk -v button="$2" '/CONFIRMDUMP/ && $(NF-2) == button {
        split($(NF-1),x,"="); split($NF,y,"="); last=x[2] " " y[2]
    } END { if (last) print last }' "$WORK/player.log")
    click "$x" "$y"
}
click 190 200
click 427 320
remove_album row-cancel cancel
[[ -s $cache/21.keep && -s $cache/25.keep && -s $cache/150.keep && -s $album/Second.mp3 ]]
click 427 320
remove_album row-remove ok
shot after-row-removal
assert_label after-row-removal 'Album 22'
[[ ! -e $cache/21.keep && ! -e $cache/25.keep && ! -e $album/Track.mp3 && -s $cache/22.keep ]]
for id in {100..150}; do
    [[ ! -e $cache/$id.keep && ! -e $album/$id.mp3 && ! -e $album/$id.mp3.tags ]]
done
[[ ! -e $album/Second.mp3 && -s $album/Second.mp3.tags ]]
click 240 320
click 430 88
remove_album inside-remove ok
[[ ! -e $CARD/.local/tidal-cache/22.keep && ! -e $CARD/Music/Tidal/Fixture/Album-22/Track.mp3 ]]
click 43 88
shot after-both-removals
assert_label after-both-removals 'No results'
printf 'TIDAL album removal worked offline from both menus; cancellation preserved audio, and confirmation deleted linked audio.
'
