#!/bin/bash
# 有的云端机器上图标服务不应答，任何程序第一次取图标就卡死；测之前先确认它好用，不好用就重启它。屏幕统一成 1024x768。
echo "machine: macOS $(sw_vers -productVersion) $(uname -m)"
clang -fobjc-arc -framework Cocoa -framework UniformTypeIdentifiers -o /tmp/ready_probe .github/mac/ready.m || exit 0
/tmp/ready_probe mode || echo "屏幕不是 1024x768：写死坐标的脚本别信"
/tmp/ready_probe size > /tmp/screen_size
for i in 1 2 3 4 5 6; do
  if perl -e 'alarm 15; exec @ARGV' /tmp/ready_probe; then [ $i = 1 ] || echo "图标服务第 $i 次才好"; exit 0; fi
  echo "图标服务没有应答，重启它"; sudo killall -9 iconservicesagent iconservicesd 2>/dev/null; sleep 3
done
echo "BAD: the icon service of this machine does not answer; nothing below can be trusted"
