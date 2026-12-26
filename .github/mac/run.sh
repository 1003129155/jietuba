#!/bin/bash
bash .github/mac/ready.sh
# 录屏的按键显示、摄像头菜单、智能选区选中钉图；只在 CI 的一次性机器上跑。
mkdir -p shots shots/rec
EXE="$PWD/build/jietuba_cpp.app/Contents/MacOS/jietuba_cpp"; DATA="$HOME/Library/Application Support/Jietuba"; REC="$PWD/shots/rec"
failed=0
bad() { echo "BAD: $*"; failed=1; }
good() { echo "OK: $*"; }
F="-framework Cocoa -framework ApplicationServices -framework Carbon -framework AVFoundation -framework CoreMedia -framework CoreVideo"
clang -fobjc-arc -Wno-deprecated-declarations $F -o drv .github/mac/drv.m || exit 1
clang -fobjc-arc -Wno-deprecated-declarations $F -o gest .github/mac/gest.m || exit 1
clang -fobjc-arc -Wno-deprecated-declarations $F -o frames .github/mac/frames.m || exit 1
settings() { mkdir -p "$DATA"; printf '[app]\nhas_run_before=true\nrecording_save_path=%s\n' "$REC" > "$DATA/local.ini"
  printf '[app]\nlanguage=zh\nlog_level=DEBUG\nrecording_format=mp4\nvideo_record_fps=30\nrecording_save_location=custom\nrecording_hide_toolbar_in_captures=false\n%s\n' "$1" > "$DATA/settings.ini"; }
bar() { ./drv windows | grep -E " [0-9]+x$1 " | sed -E 's/.*  ([-0-9.]+),([-0-9.]+) ([0-9.]+)x([0-9.]+) .*/\1 \2 \3/' | sort -k3 -n -r | head -1; }
press() { read -r bx by bw <<< "$(bar 40)"; ./drv click $((bx + bw - $1)) $((by + 20)); }
KEYS=490 CAMERA=528 RECORD=680
./drv clock 100 180 400 300 & PAGE=$!; sleep 3

echo "::group::keys in a recording"
settings recording_keys=all
"$EXE" --region 100,180,400,300 --capture=record > shots/keys.out 2> shots/keys.err & P=$!
for i in $(seq 80); do [ -n "$(bar 40)" ] && break; sleep 0.25; done; sleep 1; ./drv windows; screencapture -x shots/toolbar.png
press $KEYS; sleep 0.8; screencapture -x shots/keys_menu.png; ./drv key 53; sleep 0.4
press $CAMERA; sleep 1; screencapture -x shots/camera_menu.png; ./drv key 53; sleep 0.4
kill -0 $P && good "the menus leave the program running" || bad "gone after the menus"
./drv click 300 330; sleep 0.3; press $RECORD
for i in $(seq 60); do pgrep -f video-recorder-worker > /dev/null && break; sleep 0.1; done; pgrep -f video-recorder-worker > /dev/null && good "recording" || bad "not recording"
sleep 1.5; rm -f clicks.txt
./drv key 4; ./drv key 34; sleep 0.8; screencapture -x shots/while_recording.png; sleep 1; ./drv hot 40 cs; sleep 1.8; ./drv key 51; sleep 1.8
echo "keys the page got: $(tr '\n' ' ' < clicks.txt)"; [ "$(grep -c '^key' clicks.txt)" -ge 3 ] && good "the keys still reach the page" || bad "keys lost"
press $RECORD; for i in $(seq 60); do [ -n "$(bar 76)" ] && break; sleep 0.25; done; sleep 1.5; ./drv windows; screencapture -x shots/playback.png
read -r bx by bw <<< "$(bar 76)"; ./drv click $((bx + bw - 67)) $((by + 55)); for i in $(seq 60); do ls "$REC"/*.mp4 > /dev/null 2>&1 && ! kill -0 $P 2>/dev/null && break; sleep 0.5; done; sleep 1; screencapture -x shots/saved.png
V=$(ls "$REC"/*.mp4 2>/dev/null | head -1); [ -n "$V" ] && good "saved" || bad "nothing saved"; [ -n "$V" ] && ./frames "$V" shots/frame
kill $P 2>/dev/null; cp "$DATA"/Logs/* shots/ 2>/dev/null; sleep 1
echo "::endgroup::"

echo "::group::smart selection of a pin"
settings smart_selection=true; ./drv clearclip
"$EXE" > shots/pins.out 2> shots/pins.err & P=$!; sleep 5
./gest chord to 0 150 230 350 350; sleep 1.5; ./drv windows | tee shots/pin.txt; screencapture -x shots/pinned.png
W=$(grep -E 'layer 25 ' shots/pin.txt | sed -E 's/.*  ([-0-9.]+),([-0-9.]+) ([0-9.]+)x([0-9.]+) .*/\1 \2 \3 \4/' | sort -k3 -n -r | head -1); read -r x y w h <<< "$W"; echo "pin: $W"
if [ -n "$w" ]; then
  ./drv move 700 600; ./drv hot 18 ot; sleep 2; ./drv move $((x + w / 2)) $((y + h / 2)); sleep 1; screencapture -x shots/over_pin.png
  ./drv click $((x + w / 2)) $((y + h / 2)); sleep 1; screencapture -x shots/chosen.png; ./drv key 36; sleep 2; ./drv clip shots/chosen_clip.png | tee shots/clip.txt
  grep -q "image ${w}x${h} pixels" shots/clip.txt && good "the pin is what a click selects" || bad "not the pin ($w x $h)"
else bad "no pin"; fi
kill $P; cp "$DATA"/Logs/* shots/ 2>/dev/null
echo "::endgroup::"
kill $PAGE
ls "$HOME/Library/Logs/DiagnosticReports/" 2>/dev/null | grep -i jietuba && bad "crash report"
echo "failed=$failed"; exit 0
