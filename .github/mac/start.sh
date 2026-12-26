#!/bin/bash
# 真实程序：图标在不在、发现变量不在就重启自己会怎样、从它打开的程序带不带变量、覆盖升级后是否立刻生效
source .github/mac/real.sh; grant; warm with
MW=$(./drv screens | sed -n 's/.* 0,0 \([0-9]*\)x.*/\1/p' | head -1); echo "main screen $MW wide"
shot() { screencapture -x -R $((MW - 700)),0,700,32 shots/bar_$1.png; }
echo "::group::the menu bar icon"
settings; launch with; sleep 6; settings # 刚开机的机器第一次显示图标很慢，先热身
for v in with without; do launch $v; sleep 5; shot $v; echo "$v: pid $P $(variable $P)"; done
launch without --probe-reexec; sleep 5; P=$(pgrep -n -x jietuba); shot restarted; echo "restarted itself: pid $P $(variable $P)"
log show --last 20s --style compact --predicate 'eventMessage CONTAINS[c] "mismatched pid version"' 2>/dev/null | cut -c1-230 | tail -3
quit; /Applications/without/jietuba.app/Contents/MacOS/jietuba --probe-reexec > /dev/null 2>&1 & sleep 5; shot restarted_shell; quit
launch with; sleep 5; shot with_again; quit
echo "::endgroup::"
echo "::group::programs opened from ours"
pkill -x "System Settings"; forget; settings; launch with; sleep 5; ./drv hot 18 ot; sleep 3; ./ax $P buttons; screencapture -x shots/guide.png
at=$(./ax $P at 打开系统设置); [ -n "$at" ] && ./drv click $at; sleep 5; S=$(pgrep -x "System Settings"); if [ -n "$S" ]; then [ "$(variable $S)" = unset ] && good "System Settings opened from it does not carry the variable" || bad "System Settings carries $(variable $S)"; else echo "INFO: System Settings did not open"; fi
screencapture -x shots/settings.png; pkill -x "System Settings"; sleep 1
grant; old=$P; at=$(./ax $P at 重新打开); [ -n "$at" ] && ./drv click $at; sleep 6; P=$(pgrep -n -x jietuba); [ -n "$P" ] && [ "$P" != "$old" ] && good "reopened: pid $old -> $P, $(variable $P)" || echo "INFO: not reopened ($at)"
echo "::endgroup::"
echo "::group::an old version replaced in place"
quit; rm -rf /Applications/jietuba.app; ditto /Applications/without/jietuba.app /Applications/jietuba.app; open /Applications/jietuba.app; sleep 4; P=$(pgrep -n -x jietuba); echo "old: $(variable $P)"; quit
rm -rf /Applications/jietuba.app; ditto /Applications/with/jietuba.app /Applications/jietuba.app; open /Applications/jietuba.app; sleep 4; P=$(pgrep -n -x jietuba); [ "$(variable $P)" = MallocLargeCache=0 ] && good "in force right after the replacement" || bad "after the replacement: $(variable $P)"
quit; echo "::endgroup::"
echo "::group::recording straight from the command line"
settings "recording_format=gif"; ./drv move 300 330; launch with --region 100,180,400,300 --capture=record; sleep 4; ./drv windows; screencapture -x shots/once.png; pgrep -x jietuba > /dev/null && echo "still running" || echo "INFO: it has ended"; logs | tail -12; quit
echo "::endgroup::"
finish
