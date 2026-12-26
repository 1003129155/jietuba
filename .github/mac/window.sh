#!/bin/bash
# 让系统的 loginwindow 自己再跑一遍“启动登录项”，看它怎么启动、带不带这个变量。
source .github/mac/bundles.sh
bundle plist "" yes
/Applications/Mini-plist.app/Contents/MacOS/mini register
P=$(pgrep -x -u "$(whoami)" loginwindow || pgrep -x loginwindow | head -1); echo "loginwindow $P"; ps -o pid,user,command -p $P
cat > look.lldb <<'EOF'
image lookup -rn "LoginItemsLauncher|DelayedLoginItems|_handleLoginItems" loginwindow
disassemble -n "-[LoginItemsLauncher main]"
detach
quit
EOF
sudo perl -e 'alarm 60; exec @ARGV' xcrun lldb -p $P --batch -s look.lldb > shots/look.txt 2>&1; grep -E 'Summary|bl .*; symbol stub|bl .*;' shots/look.txt | cut -c1-200 | head -70
rm -f /tmp/mini/*.txt
cat > run.lldb <<'EOF'
expr -l objc -- @import Foundation
expr -l objc -- (void)[(NSOperationQueue *)[[NSOperationQueue alloc] init] addOperation:(NSOperation *)[[(Class)NSClassFromString(@"LoginItemsLauncher") alloc] init]]
detach
quit
EOF
sudo perl -e 'alarm 80; exec @ARGV' xcrun lldb -p $P --batch -s run.lldb 2>&1 | grep -v '^$' | cut -c1-300 | tail -40
for i in $(seq 20); do [ -s /tmp/mini/plist.txt ] && break; sleep 0.5; done
if grep -q "MallocLargeCache=0" /tmp/mini/plist.txt 2>/dev/null; then echo "OK: loginwindow starts it with the variable: $(head -1 /tmp/mini/plist.txt)"; elif [ -s /tmp/mini/plist.txt ]; then echo "BAD: without: $(head -1 /tmp/mini/plist.txt)"; else echo "INFO: loginwindow started nothing"; fi
ps -axo pid,ppid,lstart,command | grep -i "mini-plist" | grep -v grep
log show --last 1m --style compact --predicate 'process == "loginwindow"' 2>/dev/null | grep -iE 'login item|LSOpen|launch' | cut -c1-260 | tail -20
screencapture -x shots/after.png; exit 0
