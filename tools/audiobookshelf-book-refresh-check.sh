#!/usr/bin/env bash
# Sourced by the host smoke with the library home or a book list open.
# shellcheck disable=SC2154
refresh_books() {
	local route=$1 before
	before=$(grep -cF "$route" "$WORK/progress.requests")
	click 430 88 .5 # open the top-right menu
	click 300 164 1 # Refresh
	[[ $(grep -cF "$route" "$WORK/progress.requests") == "$((before + 1))" ]] || fail "Refresh did not repeat $route"
}

check_book_refresh() {
	local route
	route=$(grep -F 'filter=progress.YXVkaW8taW4tcHJvZ3Jlc3M%3D ' "$WORK/progress.requests" | tail -1 | cut -d' ' -f1,2)
	touch "$WORK/media/rename-mock-book"
	refresh_books "$route"
	scrot "$WORK/book-refreshed.png"
	tesseract "$WORK/book-refreshed.png" stdout --psm 11 2>/dev/null | grep -F 'Refreshed Journey' ||
		fail 'filtered Refresh did not display the updated title'

	touch "$WORK/media/fail-book-catalogue"
	refresh_books "$route"
	scrot "$WORK/book-refresh-failed.png"
	ffmpeg -v error -i "$WORK/book-refresh-failed.png" -vf 'crop=420:70:90:415,scale=iw*2:ih*2' \
		-frames:v 1 -f image2pipe -c:v png - | tesseract stdin stdout --psm 7 2>/dev/null | grep -F 'request failed' ||
		fail 'catalogue HTTP failure was not reported'
	click 43 676
	scrot "$WORK/book-after-failure.png"
	tesseract "$WORK/book-after-failure.png" stdout --psm 11 2>/dev/null | grep -F 'Refreshed Journey' ||
		fail 'failed Refresh discarded the visible book'
	rm -- "$WORK/media/rename-mock-book" "$WORK/media/fail-book-catalogue"
}
