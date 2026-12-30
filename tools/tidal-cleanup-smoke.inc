# The fixture has just downloaded both tracks from a known favourite.
click 43 88
click 43 88
first="$CARD/Music/Tidal/$(<"$CARD/.local/tidal-cache/21.keep")"
second="$CARD/Music/Tidal/$(<"$CARD/.local/tidal-cache/22.keep")"
[[ -s $first && -s $second ]]
sha256sum "$first" "$second" "$first.tags" "$second.tags" "$CARD/.local/tidal-cache/"{21,22}.keep >"$WORK/downloads.sha256"

remove_bookmark() {
    local source=$1 title=$2
    shot "saved-$source"
    assert_label "saved-$source" "$title"
    click 427 194
    click 295 328 # Remove from Saved for later
    shot "removed-$source"
    assert_label "removed-$source" 'No results'
    sha256sum -c "$WORK/downloads.sha256"
}

# Remove the local bookmark during an outage, then the account bookmark after refresh.
db=$CARD/.local/tidal-saved.db
sqlite3 "$db" "INSERT INTO saved(id,title) VALUES('21','Local Bookmark');"
touch "$WORK/reject-saved" "$WORK/reject-favourites"
click 180 309
remove_bookmark local 'Local Bookmark'
[[ $(sqlite3 "$db" "SELECT count(*) FROM saved WHERE id='21'") == 0 ]]
if grep -q 'DELETE ' "$WORK/mock.log"; then exit 1; fi

rm "$WORK/reject-saved"
refresh_album_list
remove_bookmark account 'Account Saved'
[[ $(grep -c 'DELETE /userCollectionSaveForLaters/me/relationships/items' "$WORK/mock.log") == 1 ]]
if grep -Eq '(POST|DELETE) /users/.*/favorites' "$WORK/mock.log"; then exit 1; fi
click 43 88
click 180 524
shot favourite-kept
assert_label favourite-kept 'Fixture Album'
assert_label favourite-kept Downloaded
rm "$WORK/reject-favourites"

preview_cleanup() {
    local y
    click 430 88
    shot cleanup-menu
    y=$(tesseract "$WORK/cleanup-menu.png" stdout --psm 11 tsv 2>/dev/null | awk -F '\t' '$12=="Remove" {print int($8+$10/2-50); exit}')
    [[ -n $y ]]
    click 310 "$y"
    shot "$1"
}

# The cleanup preview must exclude the album while it is still a favourite.
preview_cleanup cleanup-empty
ffmpeg -v error -i "$WORK/cleanup-empty.png" -vf 'crop=400:60:100:420' -frames:v 1 -f image2pipe -c:v png - |
    tesseract stdin stdout --psm 7 2>/dev/null | grep -Fx 'No results.'
sha256sum -c "$WORK/downloads.sha256"
click 42 676 # Dismiss the notice.

touch "$WORK/removed-album"
for button in cancel ok; do
    preview_cleanup cleanup-confirm
    assert_label cleanup-confirm '2 downloaded'
    [[ -s $first && -s $second ]]
    read -r x y < <(awk -v b="$button" '/CONFIRMDUMP/ && $(NF-2)==b {split($(NF-1), x, "="); split($NF, y, "="); last=x[2] " " y[2]} END {print last}' "$WORK/player.log")
    click "$x" "$y"
done
[[ $(grep -c 'GET /users/1/favorites/albums?.*orderDirection=ASC' "$WORK/mock.log") == 4 ]]
[[ ! -e $first && ! -e $second && ! -e $CARD/.local/tidal-cache/21.keep && ! -e $CARD/.local/tidal-cache/22.keep ]]
printf 'TIDAL kept favourite downloads after bookmark removal and deleted only after unfavouriting and confirmation.\n'
