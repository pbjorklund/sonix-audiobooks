# The cache scenario finishes on Favourite Albums. Each Back resets the home scroll.
open_showcase() {
    click 43 88
    xdotool mousemove --window "$WINDOW" 240 705 mousedown 1
    for y in 645 580 515 450 385 320 255 190; do
        xdotool mousemove --window "$WINDOW" 240 "$y"
        sleep .06
    done
    xdotool mouseup 1
    sleep .8
    click 180 "$1"
}
open_showcase 518
shot new-first
assert_label new-first 'New Fixture'
open_showcase 622
shot top-first
assert_label top-first 'Top Fixture'
touch "$WORK/hold-featured"
open_showcase 518
[[ -e $WORK/featured-started ]]
shot new-while-held
assert_label new-while-held 'New Fixture'
rm "$WORK/hold-featured"
printf 'TIDAL album cache, explicit refresh, stale response and separate discovery pages passed.\n'
