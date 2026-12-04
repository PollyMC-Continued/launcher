#!/usr/bin/env bash
# Drives a real Bedrock launch on a CI runner (Xvfb + software Vulkan):
#   1. starts a virtual display and launches the Bedrock instance with pollymc,
#   2. waits for the game window and the main menu, screenshots it
#      ($OUT/main-menu.png),
#   3. clicks Play -> Create New -> Create New World, waits for the world to
#      load, screenshots it ($OUT/world.png).
#
# Needed in the environment: POLLYMC (binary), DATA_DIR, INSTANCE_ID, OUT.
# Optional: MENU_TIMEOUT (s, default 1500), WORLD_TIMEOUT (s, default 420),
# and the click targets below as fractions of the screen (0-1). The click
# targets are best guesses for the Bedrock main menu at 1280x720 - tune them
# from the intermediate step-*.png screenshots if a click misses.
set -uo pipefail

: "${POLLYMC:?}" "${DATA_DIR:?}" "${INSTANCE_ID:?}" "${OUT:?}"
MENU_TIMEOUT="${MENU_TIMEOUT:-1500}"
WORLD_TIMEOUT="${WORLD_TIMEOUT:-420}"
W=1280
H=720

PLAY_X="${PLAY_X:-0.50}";          PLAY_Y="${PLAY_Y:-0.42}"
CREATE_NEW_X="${CREATE_NEW_X:-0.80}"; CREATE_NEW_Y="${CREATE_NEW_Y:-0.17}"
NEW_WORLD_X="${NEW_WORLD_X:-0.50}";   NEW_WORLD_Y="${NEW_WORLD_Y:-0.30}"
CREATE_X="${CREATE_X:-0.50}";         CREATE_Y="${CREATE_Y:-0.93}"

mkdir -p "$OUT"
export DISPLAY=:99

Xvfb :99 -screen 0 "${W}x${H}x24" -nolisten tcp >"$OUT/xvfb.log" 2>&1 &
XVFB_PID=$!
sleep 2

cleanup() {
  [ -n "${LAUNCHER_PID:-}" ] && kill "$LAUNCHER_PID" 2>/dev/null
  pkill -f wineserver 2>/dev/null
  pkill -f 'Minecraft.Windows' 2>/dev/null
  kill "$XVFB_PID" 2>/dev/null
}
trap cleanup EXIT

shot() { import -window root "$OUT/$1.png" 2>>"$OUT/import.log"; }

click() { # click <fx> <fy>
  local x y
  x=$(awk -v f="$1" -v w="$W" 'BEGIN{printf "%d", f*w}')
  y=$(awk -v f="$2" -v h="$H" 'BEGIN{printf "%d", f*h}')
  xdotool mousemove --sync "$x" "$y"
  sleep 0.5
  xdotool click 1
}

nonblank() { # nonblank <png>: true when the image is not (nearly) all black
  local mean
  mean=$(convert "$1" -colorspace Gray -format '%[fx:mean]' info: 2>/dev/null || echo 0)
  echo "  mean brightness of $(basename "$1"): $mean"
  awk -v m="$mean" 'BEGIN{exit !(m > 0.01)}'
}

echo "== Launching instance $INSTANCE_ID (offline, headless Qt, game on $DISPLAY)"
QT_QPA_PLATFORM=offscreen POLLYMC_NO_SPLASH=1 \
  "$POLLYMC" --dir "$DATA_DIR" --launch "$INSTANCE_ID" --offline Player \
  >"$OUT/launcher.log" 2>&1 &
LAUNCHER_PID=$!

echo "== Waiting up to ${MENU_TIMEOUT}s for the game window"
deadline=$((SECONDS + MENU_TIMEOUT))
win=""
while [ $SECONDS -lt $deadline ]; do
  if ! kill -0 "$LAUNCHER_PID" 2>/dev/null; then
    echo "::error::The launcher exited before a game window appeared"
    tail -n 60 "$OUT/launcher.log"
    shot failure-no-window
    exit 1
  fi
  win=$(xdotool search --onlyvisible --name '.' 2>/dev/null | head -n 1)
  [ -n "$win" ] && break
  sleep 5
done
if [ -z "$win" ]; then
  echo "::error::No game window within ${MENU_TIMEOUT}s"
  tail -n 60 "$OUT/launcher.log"
  shot failure-no-window
  exit 1
fi
echo "   window id $win: $(xdotool getwindowname "$win" 2>/dev/null)"

# Software Vulkan is slow: give the menu time to finish loading and settle.
echo "== Window is up; letting the main menu load"
sleep 120
shot main-menu
nonblank "$OUT/main-menu.png" || echo "::warning::The main-menu screenshot looks black (the game may still be loading)"

echo "== Single-player: Play -> Create New -> Create New World -> Create"
click "$PLAY_X" "$PLAY_Y";               sleep 8;  shot step-1-play
click "$CREATE_NEW_X" "$CREATE_NEW_Y";   sleep 8;  shot step-2-create-new
click "$NEW_WORLD_X" "$NEW_WORLD_Y";     sleep 10; shot step-3-new-world-screen
click "$CREATE_X" "$CREATE_Y";           sleep 5;  shot step-4-create-clicked

echo "== Waiting up to ${WORLD_TIMEOUT}s for the world to load"
sleep "$WORLD_TIMEOUT"
shot world
nonblank "$OUT/world.png" || echo "::warning::The world screenshot looks black"

if [ ! -s "$OUT/main-menu.png" ] || [ ! -s "$OUT/world.png" ]; then
  echo "::error::A screenshot is missing"
  exit 1
fi
echo "== Done"
