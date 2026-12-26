# 供各块共用：装好同一个程序的两份，一份带 Info.plist 里的开关（with），一份去掉（without）；都经 open 启动
mkdir -p shots /tmp/app; echo "$(sw_vers | tr '\n' ' ') $(uname -m) memory $(($(sysctl -n hw.memsize) / 1048576)) MB"
bad() { echo "BAD: $*"; }
good() { echo "OK: $*"; }
W="-Wno-deprecated-declarations"
clang -fobjc-arc $W -framework Cocoa -framework ApplicationServices -framework Carbon -framework AVFoundation -framework CoreMedia -framework CoreVideo -o drv .github/mac/drv.m || exit 1
clang -fobjc-arc $W -framework Cocoa -framework ApplicationServices -framework Carbon -o tm .github/mac/tm.m || exit 1
clang -fobjc-arc $W -framework Cocoa -framework ApplicationServices -o ax .github/mac/ax.m || exit 1
clang -fobjc-arc $W -framework Cocoa -framework QuartzCore -o scene .github/mac/scene.m || exit 1
if [ -f app/app.tgz ]; then tar xzf app/app.tgz -C /tmp/app || exit 1; else hdiutil attach -nobrowse -readonly -mountpoint /tmp/dmg "$(ls app/*.dmg | head -1)" > /dev/null && ditto /tmp/dmg/jietuba.app /tmp/app/jietuba.app && hdiutil detach /tmp/dmg > /dev/null || exit 1; fi
ID=io.github.1003129155.jietuba; DATA="$HOME/Library/Application Support/Jietuba"; TCC="/Library/Application Support/com.apple.TCC/TCC.db"
for v in with without; do mkdir -p /Applications/$v; ditto /tmp/app/jietuba.app /Applications/$v/jietuba.app; done
PL=Contents/Info.plist; plutil -extract LSEnvironment json -o /dev/null /Applications/with/jietuba.app/$PL 2>/dev/null || plutil -insert LSEnvironment -json '{"MallocLargeCache":"0"}' /Applications/with/jietuba.app/$PL
plutil -remove LSEnvironment /Applications/without/jietuba.app/$PL 2>/dev/null; for v in with without; do codesign --force --sign - /Applications/$v/jietuba.app 2>/dev/null; codesign --verify --deep /Applications/$v/jietuba.app || bad "$v: broken signature"; done
echo "with: $(plutil -extract LSEnvironment json -o - /Applications/with/jietuba.app/Contents/Info.plist)  without: $(plutil -extract LSEnvironment json -o - /Applications/without/jietuba.app/Contents/Info.plist 2>&1 | head -1 | cut -c1-90)"
grant() { local s; for s in kTCCServiceScreenCapture kTCCServiceAccessibility; do sudo sqlite3 "$TCC" "insert or replace into access(service,client,client_type,auth_value,auth_reason,auth_version,flags) values('$s','$ID',0,2,4,1,0)" || bad "cannot grant $s"; done; sudo killall tccd 2>/dev/null; sleep 1; }
row() { sudo sqlite3 "$TCC" "insert or replace into access(service,client,client_type,auth_value,auth_reason,auth_version,flags) values('$1','$2',1,2,4,1,0)"; }
for s in kTCCServiceAccessibility kTCCServicePostEvent kTCCServiceScreenCapture; do row $s /opt/hca/hosted-compute-agent; row $s /bin/bash; done
prompts() { perl -e 'alarm 12; exec @ARGV' osascript -e 'tell application "System Events" to count windows of (first process whose name is "UserNotificationCenter")' 2>/dev/null || echo 0; }
allow() { # 系统第一次截图时自己问的那一句，点“允许”
  local n at; n=$(prompts); [ "$n" = 0 ] && return; screencapture -x shots/question.png
  at=$(./ax $(pgrep -x UserNotificationCenter) at Allow); echo "the system asks ($n), Allow at $at"; if [ -n "$at" ]; then ./drv click $at; else osascript -e 'tell application "System Events" to tell (first process whose name is "UserNotificationCenter") to click button "Allow" of window 1' 2>&1 | cut -c1-120; fi; sleep 1; echo "left: $(prompts)"; }
warm() { # with|without：先截一张，把系统的提问处理掉
  settings; launch $1 || return; sleep 4; echo "$1 first capture: $(./tm hotwait 18 103 8000) ms"; sleep 1.5; allow; ./drv key 53; sleep 1; ./drv windows | grep -q 'layer 103 ' && ./drv key 53; echo "$1 second capture: $(./tm hotwait 18 103 8000) ms"; sleep 1; allow; screencapture -x shots/warm_$1.png; ./drv key 53; sleep 0.5; quit; }
forget() { sudo sqlite3 "$TCC" "delete from access where client='$ID'"; tccutil reset All $ID > /dev/null 2>&1; sudo killall tccd; sleep 1; }
settings() { rm -rf "$DATA"; mkdir -p "$DATA"; printf '[app]\nlanguage=zh\nlog_level=DEBUG\n%s\n' "$1" > "$DATA/settings.ini"; printf '[app]\nhas_run_before=true\n' > "$DATA/local.ini"; }
variable() { ps eww -o command= -p "$1" | tr ' ' '\n' | grep '^MallocLargeCache' || echo unset; }
quit() { local k; pkill -x jietuba; for k in $(seq 40); do pgrep -x jietuba > /dev/null || return; sleep 0.1; done; pkill -9 -x jietuba; }
launch() { # with|without 参数… → P
  local v=$1 want k; shift; quit; [ "$LAST" = $v ] || { grant; LAST=$v; }; if [ $# = 0 ]; then open -n /Applications/$v/jietuba.app; else open -n /Applications/$v/jietuba.app --args "$@"; fi
  P=; for k in $(seq 60); do P=$(pgrep -n -x jietuba); [ -n "$P" ] && break; sleep 0.25; done; [ -n "$P" ] || { bad "$v: not started"; return 1; }
  want=unset; [ $v = with ] && want=MallocLargeCache=0; [ "$(variable $P)" = $want ] || bad "$v: the variable is $(variable $P)"; }
fp() { ./tm fp $P; }
bar() { ./drv windows | grep -E " [0-9]+x$1 " | sed -E 's/.*  ([-0-9.]+),([-0-9.]+) ([0-9.]+)x([0-9.]+) .*/\1 \2 \3/' | sort -k3 -n -r | head -1; } # 这个高度里最宽的窗口：左 上 宽
button() { # 名字 工具栏高 横向位置（负数从右边数） 纵向位置：按名字找，找不到按位置算
  local at bx by bw; at=$(./ax $P at "$1" 2>/dev/null); if [ -z "$at" ]; then read -r bx by bw <<< "$(bar $2)"; [ -n "$bw" ] && at="$(($3 > 0 ? bx + $3 : bx + bw + $3)) $((by + $4))"; fi; echo "$at"; }
cpu() { ps -o time= -p $P | awk -F'[:.]' '{ print ($1 * 60 + $2) * 1000 + $3 * 10 }'; }
logs() { cat "$DATA/Logs/"* 2>/dev/null; }
screen() { # 宽 高 [flat]：虚拟屏，→ X Y WW HH（点）
  local k
  [ -n "$SCREEN" ] && { kill $SCREEN; sleep 2; }
  ./tm display $1 $2 900 $3 > shots/display$3.txt 2>&1 & SCREEN=$!; for k in $(seq 40); do grep -q '^bounds' shots/display$3.txt && break; sleep 0.25; done
  read -r _ X Y WW HH <<< "$(grep '^bounds' shots/display$3.txt)"; ./drv screens; [ -n "$X" ] || { bad "no virtual screen"; cat shots/display$3.txt; }; }
finish() { [ -n "$SCREEN" ] && kill $SCREEN; mkdir -p shots/logs; cp "$DATA/Logs/"* shots/logs/ 2>/dev/null; ls "$HOME/Library/Logs/DiagnosticReports" 2>/dev/null | grep -i jietuba && bad "crash report"; exit 0; }
