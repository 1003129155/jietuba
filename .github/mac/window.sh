#!/bin/bash
# 让系统的 loginwindow 自己再跑一遍“启动登录项”，看它怎么启动、带不带这个变量。
source .github/mac/bundles.sh
bundle plist "" yes
/Applications/Mini-plist.app/Contents/MacOS/mini register
P=$(pgrep -x -u "$(whoami)" loginwindow || pgrep -x loginwindow | head -1); echo "loginwindow $P"; ps -o pid,user,command -p $P
cat > look.lldb <<'EOF'
settings set target.process.thread.step-avoid-regexp ""
expr -l objc -O -- (id)[(id)NSClassFromString(@"LoginItemsLauncher") performSelector:(SEL)NSSelectorFromString(@"_methodDescription")]
expr -l objc -O -- (id)[(id)NSClassFromString(@"DelayedLoginItems") performSelector:(SEL)NSSelectorFromString(@"_shortMethodDescription")]
expr -l objc -O -- (id)[(id)NSClassFromString(@"ApplicationManager") performSelector:(SEL)NSSelectorFromString(@"_shortMethodDescription")]
detach
quit
EOF
sudo perl -e 'alarm 80; exec @ARGV' xcrun lldb -p $P --batch -s look.lldb 2>&1 | grep -v '^$' | cut -c1-240 | head -260 | tee shots/classes.txt | grep -iE 'error|login|launch|item|attach|start|main|init' | head -90
rm -f /tmp/mini/*.txt
cat > run.lldb <<'EOF'
expr -l objc -- @import Foundation
expr -l objc -O -- (id)NSClassFromString(@"LoginItemsLauncher")
expr -l objc -- id $l = (id)[[(Class)NSClassFromString(@"LoginItemsLauncher") alloc] init]
expr -l objc -O -- $l
expr -l objc -- (void)[(NSOperationQueue *)[[NSOperationQueue alloc] init] addOperation:(NSOperation *)$l]
detach
quit
EOF
sudo perl -e 'alarm 80; exec @ARGV' xcrun lldb -p $P --batch -s run.lldb 2>&1 | grep -v '^$' | cut -c1-300 | tail -40
for i in $(seq 20); do [ -s /tmp/mini/plist.txt ] && break; sleep 0.5; done
if grep -q "MallocLargeCache=0" /tmp/mini/plist.txt 2>/dev/null; then echo "OK: loginwindow starts it with the variable: $(head -1 /tmp/mini/plist.txt)"; elif [ -s /tmp/mini/plist.txt ]; then echo "BAD: without: $(head -1 /tmp/mini/plist.txt)"; else echo "INFO: loginwindow started nothing"; fi
screencapture -x shots/after.png; exit 0
