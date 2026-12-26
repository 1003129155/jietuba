# 供各块共用：装好同一个程序的两份，一份带 Info.plist 里的开关（with），一份去掉（without）；都经 open 启动
mkdir -p shots /tmp/app; echo "$(sw_vers | tr '\n' ' ') $(uname -m) memory $(($(sysctl -n hw.memsize) / 1048576)) MB"
bad() { echo "BAD: $*"; }
good() { echo "OK: $*"; }
W="-Wno-deprecated-declarations"
clang -fobjc-arc $W -framework Cocoa -framework ApplicationServices -framework Carbon -framework AVFoundation -framework CoreMedia -framework CoreVideo -o drv .github/mac/drv.m || exit 1
clang -fobjc-arc $W -framework Cocoa -framework ApplicationServices -framework Carbon -o tm .github/mac/tm.m || exit 1
clang -fobjc-arc $W -framework Cocoa -framework ApplicationServices -o ax .github/mac/ax.m || exit 1
clang -fobjc-arc $W -framework Cocoa -framework QuartzCore -o scene .github/mac/scene.m || exit 1
tar xzf app/app.tgz -C /tmp/app || exit 1
ID=io.github.1003129155.jietuba; DATA="$HOME/Library/Application Support/Jietuba"; TCC="/Library/Application Support/com.apple.TCC/TCC.db"
for v in with without; do mkdir -p /Applications/$v; ditto /tmp/app/jietuba.app /Applications/$v/jietuba.app; done
plutil -remove LSEnvironment /Applications/without/jietuba.app/Contents/Info.plist && codesign --force --sign - /Applications/without/jietuba.app 2>/dev/null
echo "with: $(plutil -extract LSEnvironment json -o - /Applications/with/jietuba.app/Contents/Info.plist)  without: $(plutil -extract LSEnvironment json -o - /Applications/without/jietuba.app/Contents/Info.plist 2>&1 | head -1 | cut -c1-90)"
grant() { for s in kTCCServiceScreenCapture kTCCServiceAccessibility; do sudo sqlite3 "$TCC" "insert or replace into access(service,client,client_type,auth_value,auth_reason,auth_version,flags) values('$s','$ID',0,2,4,1,0)" || bad "cannot grant $s"; done; sudo killall tccd; sleep 1; }
forget() { sudo sqlite3 "$TCC" "delete from access where client='$ID'"; tccutil reset All $ID > /dev/null 2>&1; sudo killall tccd; sleep 1; }
settings() { rm -rf "$DATA"; mkdir -p "$DATA"; printf '[app]\nlanguage=zh\nlog_level=DEBUG\n%s\n' "$1" > "$DATA/settings.ini"; printf '[app]\nhas_run_before=true\n' > "$DATA/local.ini"; }
variable() { ps eww -o command= -p "$1" | tr ' ' '\n' | grep '^MallocLargeCache' || echo unset; }
quit() { pkill -x jietuba; for i in $(seq 40); do pgrep -x jietuba > /dev/null || return; sleep 0.1; done; pkill -9 -x jietuba; }
launch() { # with|without 参数… → P
  local v=$1 want; shift; quit; if [ $# = 0 ]; then open -n /Applications/$v/jietuba.app; else open -n /Applications/$v/jietuba.app --args "$@"; fi
  P=; for i in $(seq 60); do P=$(pgrep -n -x jietuba); [ -n "$P" ] && break; sleep 0.25; done; [ -n "$P" ] || { bad "$v: not started"; return 1; }
  want=unset; [ $v = with ] && want=MallocLargeCache=0; [ "$(variable $P)" = $want ] || bad "$v: the variable is $(variable $P)"; }
fp() { ./tm fp $P; }
cpu() { ps -o time= -p $P | awk -F'[:.]' '{ print ($1 * 60 + $2) * 1000 + $3 * 10 }'; }
logs() { cat "$DATA/Logs/"* 2>/dev/null; }
screen() { # 宽 高 [flat]：虚拟屏，→ X Y WW HH（点）
  [ -n "$SCREEN" ] && { kill $SCREEN; sleep 2; }
  ./tm display $1 $2 900 $3 > shots/display$3.txt 2>&1 & SCREEN=$!; for i in $(seq 40); do grep -q '^bounds' shots/display$3.txt && break; sleep 0.25; done
  read -r _ X Y WW HH <<< "$(grep '^bounds' shots/display$3.txt)"; ./drv screens; [ -n "$X" ] || { bad "no virtual screen"; cat shots/display$3.txt; }; }
finish() { [ -n "$SCREEN" ] && kill $SCREEN; mkdir -p shots/logs; cp "$DATA/Logs/"* shots/logs/ 2>/dev/null; ls "$HOME/Library/Logs/DiagnosticReports" 2>/dev/null | grep -i jietuba && bad "crash report"; exit 0; }
