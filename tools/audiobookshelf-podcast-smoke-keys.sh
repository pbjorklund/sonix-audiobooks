# Sourced by audiobookshelf-podcast-smoke.sh after the real player starts a fixture episode.
wait_for 'full stream before side-key seek' cmp -s "$cache" "$MEDIA"
xdotool key --window "$WINDOW" n
wait_for 'side-key pause' grep -q 'paused (stream dropped' "$WORK/first.log"
xdotool key --window "$WINDOW" --delay 100 b
wait_for 'side-key seek within the episode' grep -q 'seeking to ' "$WORK/first.log"
awk '/seeking to / {ok = ($(NF-1) >= 30 && $(NF-1) <= 36); exit} END {exit !ok}' "$WORK/first.log" || fail 'forward ignored the 30-second skip interval'
[[ $(grep -c 'play requested' "$WORK/first.log") == 1 ]] || fail 'forward switched to another episode'
printf 'R1 play/pause and forward seek passed without changing episodes.\n'
exit 0
