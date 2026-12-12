# The fixture has just downloaded both tracks from a known favourite.
click 43 88
click 43 88
click 180 524
first="$CARD/Music/Tidal/$(<"$CARD/.local/tidal-cache/21.keep")"
second="$CARD/Music/Tidal/$(<"$CARD/.local/tidal-cache/22.keep")"
[[ -s $first && -s $second ]]
touch "$WORK/removed-album"
for button in cancel ok; do
    click 430 88
    shot cleanup-menu
    y=$(tesseract "$WORK/cleanup-menu.png" stdout --psm 11 tsv 2>/dev/null | awk -F '\t' '$12=="Remove" {print int($8+$10/2-50); exit}')
    [[ -n $y ]]
    click 310 "$y"
    shot cleanup-confirm
    assert_label cleanup-confirm '2 downloaded'
    [[ -s $first && -s $second ]]
    read -r x y < <(awk -v b="$button" '/CONFIRMDUMP/ && $(NF-2)==b {split($(NF-1), x, "="); split($NF, y, "="); last=x[2] " " y[2]} END {print last}' "$WORK/player.log")
    click "$x" "$y"
done
[[ $(grep -c 'GET /users/1/favorites/albums?.*orderDirection=ASC' "$WORK/mock.log") == 3 ]]
[[ ! -e $first && ! -e $second && ! -e $CARD/.local/tidal-cache/21.keep && ! -e $CARD/.local/tidal-cache/22.keep ]]
printf 'TIDAL favourites, album refresh, cleanup cancellation and confirmed SD removal passed.\n'
