#!/bin/bash
# 录屏和回放：帧数、CPU、内存，带开关和不带交替
source .github/mac/real.sh; grant; warm with; warm without
gif() { # 名字 with|without 区域：先常驻，再像平时那样发来一个录屏请求；取图只取鼠标所在的屏，先移过去
  local name=$1 a b m at k round
  settings "recording_format=gif
[gif]
fps=24"; launch $2 || return; sleep 3; ./drv move $((X + 900)) $((Y + 500)); sleep 0.5; open -n /Applications/$2/jietuba.app --args --region $3 --capture=record; for k in $(seq 40); do [ -n "$(bar 40)" ] && break; sleep 0.25; done; sleep 1; allow
  at=$(button 开始录制 40 -490 20); [ -n "$at" ] || { bad "$name: no record button"; ./ax $P buttons; ./drv windows; screencapture -x shots/$name.none.png; logs | tail -8; return; }
  [ -f shots/buttons.txt ] || { ./ax $P buttons > shots/buttons.txt; cat shots/buttons.txt; ./drv windows; echo "record at $at, bar $(bar 40)"; screencapture -x -D 2 shots/toolbar.png; }
  a=$(cpu); ./drv click $at; ./drv move $((X + 900)) $((Y + 500)); sleep 8; b=$(cpu); m=$(fp); [ -f shots/recording.png ] || screencapture -x -D 2 shots/recording.png; at=$(button 停止录制 40 -490 20); ./drv click $at; for k in $(seq 40); do logs | grep -q 切换到回放模式 && break; sleep 0.25; done; sleep 2
  echo "$name recorded: $(logs | grep -oE '录制开始: .*|停止录制, 共 [0-9]+ 帧' | tail -2 | tr '\n' ' '), cpu $((b - a)) ms in 8 s, $m MB"
  for round in 1 2; do at=$(button 播放 76 27 55); [ -n "$at" ] || { bad "$name: no playback"; screencapture -x -D 2 shots/$name.noplay.png; logs | tail -8; break; }; [ $round = 1 ] && { ./ax $P buttons > shots/$name.playback.txt; screencapture -x -D 2 shots/$name.playback.png; }; a=$(cpu); ./drv click $at; sleep 3; m=$(fp); for k in $(seq 60); do [ "$(logs | grep -c 回放结束)" -ge $round ] && break; sleep 0.25; done; b=$(cpu); echo "$name played: $(logs | grep -o 'PROBE.*' | tail -1), cpu $((b - a)) ms, $m MB"; sleep 1; done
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
