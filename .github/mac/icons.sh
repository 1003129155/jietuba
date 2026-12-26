#!/bin/bash
# 重启自己一次之后菜单栏图标还在不在，每种情况单独拍；从我们打开的程序会不会带上这个变量；大块内存每次申请要多花多少。
source .github/mac/bundles.sh
bundle plain "" ""; bundle plist "" yes; bundle exec "-DREEXEC" ""; bundle both "-DREEXEC" yes; bundle forget "-DFORGET" yes
case_() { # 名字 要打开的程序…
  local name=$1; shift; fresh; sleep 0.8; for n in "$@"; do open "/Applications/Mini-$n.app"; done; sleep 4.5
  screencapture -x "shots/$name.png"; echo "--- $name"; for n in "$@"; do echo "$n: $(tail -2 /tmp/mini/$n.txt | tr '\n' ' ')"; done; }
case_ 1_plain plain; case_ 2_plist plist; case_ 3_exec exec; case_ 4_both both; case_ 5_three plain plist both; case_ 6_four plain plist exec both; case_ 7_plain_again plain; case_ 8_exec_then exec
open /Applications/Mini-plain.app; sleep 4.5; screencapture -x shots/8_exec_then.png
echo "::group::opened by ours"
for n in plist forget; do fresh; open /Applications/Mini-$n.app --args opens /Applications/Mini-plain.app; sleep 3; echo "$n opens another program: $(head -1 /tmp/mini/plain.txt)"; done
fresh; open /Applications/Mini-plist.app --args opens https://example.com; sleep 6; S=$(pgrep -x Safari | head -1); echo "the browser: pid $S $(ps eww -o command= -p ${S:-1} | tr ' ' '\n' | grep -i malloc)"; pkill -x Safari
echo "::endgroup::"
echo "::group::cost of a fresh buffer"
clang -O0 -o probe .github/mac/probe.c && for i in 1 2; do ./probe cycle quick; MallocLargeCache=0 ./probe cycle quick; done
echo "::endgroup::"
fresh; exit 0
