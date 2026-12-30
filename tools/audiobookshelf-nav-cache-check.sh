#!/usr/bin/env bash
# Sourced by the podcast smoke harness after opening Latest Episodes.
# shellcheck disable=SC2154
shot nav-online
grep_label nav-online 'Episode 001' || fail 'Latest did not paint its online page'
click 43 88
touch "$WORK/nav-wifi-off"
requests=$(wc -l <"$WORK/progress.requests")
click 43 88
shot nav-offline-libraries
grep_label nav-offline-libraries 'Fixture Talk Shows' || fail 'Wi-Fi off hid the cached library'
click 250 736
click 250 307
shot nav-offline-latest
grep_label nav-offline-latest 'Episode 001' || fail 'Wi-Fi off hid the cached Latest page'
[[ $(wc -l <"$WORK/progress.requests") == "$requests" ]] || fail 'Offline revisit made an HTTP request'
printf 'Podcast navigation retained libraries and Latest Episodes with Wi-Fi off and zero HTTP requests.\n'
