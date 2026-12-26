#!/bin/bash
# 录屏和回放：帧数、CPU、内存，带开关和不带交替
source .github/mac/real.sh; grant; warm with; warm without
square() { ./ax $P buttons 2>/dev/null | awk -v n="$1" '$4 >= 22 && $4 - $5 <= 8 && $5 - $4 <= 8 { if (++k == n) { printf "%d %d\n", $2 + $4 / 2, $3 + $5 / 2; exit } }'; }
gif() { # 名字 with|without 区域：先常驻，再像平时那样发来一个录屏请求
  local name=$1 a b m at k round
  settings "recording_format=gif
[gif]
fps=24"; launch $2 || return; sleep 3; open -n /Applications/$2/jietuba.app --args --region $3 --capture=record; for k in $(seq 40); do [ -n "$(square 1)" ] && break; sleep 0.25; done; sleep 1; allow
  at=$(square 1); [ -n "$at" ] || { bad "$name: no record button"; ./ax $P buttons; ./drv windows; screencapture -x shots/$name.none.png; logs | tail -15; return; }
  [ -f shots/buttons.txt ] || { ./ax $P buttons | tee shots/buttons.txt; }
  a=$(cpu); ./drv click $at; ./drv move $((${at% *} + 3)) $((${at#* } + 90)); sleep 8; b=$(cpu); m=$(fp); ./drv click $at; for k in $(seq 40); do logs | grep -q 切换到回放模式 && break; sleep 0.25; done; sleep 2
  echo "$name recorded: $(logs | grep -oE '共 [0-9]+ 帧' | tail -1), cpu $((b - a)) ms in 8 s, $m MB"
  for round in 1 2; do at=$(square 1); [ $round = 1 ] && { ./ax $P buttons > shots/$name.playback.txt; screencapture -x -D 2 shots/$name.playback.png; }; a=$(cpu); ./drv click $at; sleep 3; m=$(fp); for k in $(seq 60); do [ "$(logs | grep -c 回放结束)" -ge $round ] && break; sleep 0.25; done; b=$(cpu); echo "$name played: $(logs | grep -o 'PROBE.*' | tail -1), cpu $((b - a)) ms, $m MB"; sleep 1; done
  sleep 3; echo "$name left open: $(fp) MB"; cp "$DATA/Logs/"runtime* shots/$name.log; quit; }
echo "::group::1920x1080 points of a Retina screen"
screen 3840 2160; ./scene $X $Y $WW $HH & SCENE=$!; sleep 2; screencapture -x -D 2 shots/scene.png
for turn in 1 2; do gif gif_without$turn without $X,$Y,$WW,$HH; gif gif_with$turn with $X,$Y,$WW,$HH; done
echo "::endgroup::"
echo "::group::the MP4 recorder, 3840x2160 pixels, 60 a second"
EXE=/Applications/without/jietuba.app/Contents/MacOS/jietuba
for turn in 1 2; do for v in unset 0; do echo "MallocLargeCache $v"; if [ $v = 0 ]; then export MallocLargeCache=0; else unset MallocLargeCache; fi; python3 .github/mac/rec.py $EXE /tmp/r.mp4 ${X%.*} ${Y%.*} $WW $HH 60 7; done; done; unset MallocLargeCache; ./drv movie /tmp/r.mp4
kill $SCENE; echo "::endgroup::"
echo "::group::3840x2160 points, an ordinary 4K screen"
screen 3840 2160 flat; ./scene $X $Y $WW $HH & SCENE=$!; sleep 2; screencapture -x -D 2 shots/scene_flat.png
for v in without with; do gif flat_$v $v $X,$Y,$WW,$HH; done; kill $SCENE
echo "::endgroup::"
finish
