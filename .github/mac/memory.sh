#!/bin/bash
# 截图后闲置时占多少内存、遮罩多久出来、识别要多久：带开关和不带交替各两次。前 4 张选 800×600，后 4 张在两倍密度的 4K 屏上选几乎整屏
source .github/mac/real.sh; grant; screen 3840 2160
open -a TextEdit "$PWD/cpp/resources/Info.plist.in"; sleep 2; ./drv screens; warm with; warm without
gone() { local k; for k in $(seq 32); do ./drv windows | grep -q 'layer 103 ' || return 0; sleep 0.25; done; return 1; }
group() { # with|without 第几次
  local name=$1$2 times="" line i k n t; echo "::group::$name"; settings; launch $1 || return; sleep 5; line="$name MB: start $(fp)"
  for i in 1 2 3 4 5 6 7 8; do # 取图只取鼠标所在的屏
    if [ $i -le 4 ]; then ./drv move 300 300; else ./drv move $((${X%.*} + 900)) $((${Y%.*} + 500)); fi; sleep 0.3
    t=$(./tm hotwait 18 103 6000); times="$times $t"; [ "$t" = -1 ] && { bad "$name capture $i: no overlay"; ./drv windows; screencapture -x shots/$name.none.png; continue; }
    sleep 0.6; [ $i = 1 ] && { allow; screencapture -x shots/$name.overlay.png; line="$line, overlay $(fp)"; }
    if [ $i -le 4 ]; then ./drv drag 100 100 899 699; else ./drv drag $((${X%.*} + 60)) $((${Y%.*} + 60)) $((${X%.*} + 1860)) $((${Y%.*} + 1020)); fi; sleep 0.5; [ $i = 5 ] && screencapture -x -D 2 shots/$name.large.png; ./drv key 36; gone || { bad "$name capture $i: the overlay stays"; ./drv key 53; sleep 1; }; sleep 0.4; case $i in 1|4|8) line="$line, after $i $(fp)";; esac
  done
  sleep 3; line="$line, 3 s $(fp)"; sleep 12; echo "$line, 15 s $(fp)"; echo "$name overlay ms:$times"
  vmmap -summary $P > shots/$name.vmmap.txt 2>&1; grep -E 'Physical footprint|^MALLOC_LARGE' shots/$name.vmmap.txt
  # 贴图后会自动识别；每次请求都转交给常驻的那个
  for i in 1 2 3 4 5 6; do n=$(logs | grep -c OCR处理完成); open -n /Applications/$1/jietuba.app --args --region 100,100,800,560 --capture=pin; for k in $(seq 60); do [ "$(logs | grep -c OCR处理完成)" -gt "$n" ] && break; sleep 0.2; done; sleep 0.3; done
  echo "$name recognition s: $(logs | grep -o 'OCR处理完成.*' | grep -oE '[0-9]+\.[0-9]+' | tr '\n' ' ')"; sleep 5; echo "$name MB after recognition: $(fp)"; screencapture -x shots/$name.pins.png; quit; echo "::endgroup::"; }
for turn in 1 2; do group without $turn; group with $turn; done
finish
