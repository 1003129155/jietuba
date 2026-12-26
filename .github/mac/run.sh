#!/bin/bash
# 小实验：MallocLargeCache 从哪些启动方式能传进程序；启动后重启自己一次会不会丢菜单栏图标；开机自启这条路带不带它。
mkdir -p shots /tmp/mini; chmod 777 /tmp/mini
sw_vers | tr '\n' ' '; uname -m
clang -O0 -o probe .github/mac/probe.c || exit 1
clang -o switch .github/mac/switch.m || exit 1

bundle() { # 名字 编译参数 是否写进 plist
  local app="/Applications/Mini-$1.app"; rm -rf "$app"; mkdir -p "$app/Contents/MacOS"
  local extra=""; [ -n "$3" ] && extra="<key>LSEnvironment</key><dict><key>MallocLargeCache</key><string>0</string></dict>"
  cat > "$app/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict><key>CFBundleIdentifier</key><string>local.mini.$1</string><key>CFBundleName</key><string>Mini-$1</string>
<key>CFBundleExecutable</key><string>mini</string><key>CFBundlePackageType</key><string>APPL</string><key>CFBundleVersion</key><string>1</string>
<key>LSUIElement</key><true/><key>LSMinimumSystemVersion</key><string>14.0</string>$extra</dict></plist>
EOF
  clang -fobjc-arc $2 -framework Cocoa -framework ServiceManagement -o "$app/Contents/MacOS/mini" .github/mac/mini.m || exit 1
  codesign --force --sign - "$app"
}
bundle plain "" ""; bundle plist "" yes; bundle exec "-DREEXEC" ""; bundle both "-DREEXEC" yes
says() { tail -"${2:-1}" "/tmp/mini/$1.txt" 2>/dev/null; }
fresh() { pkill -x mini; sleep 0.7; rm -f /tmp/mini/*.txt; }
check() { # 说明 名字 期望的值
  local line; for i in $(seq 40); do line=$(grep started "/tmp/mini/$2.txt" 2>/dev/null | tail -1); [ -n "$line" ] && break; sleep 0.25; done
  case "$line" in *"MallocLargeCache=$3 "*) echo "OK: $1: $line";; *) echo "BAD: $1: expected $3, got: ${line:-nothing}";; esac; }

echo "::group::allocator"
for v in unset 0; do for m in burst grow; do if [ $v = unset ]; then ./probe $m quick; else MallocLargeCache=$v ./probe $m quick; fi; done; done 2>&1 | tee shots/probe.txt
cp probe probe_hard; codesign --force --sign - --options runtime probe_hard; echo "hardened runtime:"; MallocLargeCache=0 ./probe_hard burst quick
echo "space efficient:"; MallocSpaceEfficient=1 ./probe burst quick
echo "::endgroup::"

echo "::group::which starts carry it"
fresh; open /Applications/Mini-plist.app; check "open" plist 0
fresh; /Applications/Mini-plist.app/Contents/MacOS/mini & check "the executable by itself" plist "(unset)"
fresh; osascript -e 'tell application "Finder" to open (POSIX file "/Applications/Mini-plist.app" as alias)' > /dev/null 2>&1; check "Finder" plist 0
# 程序授权后重新打开自己用的那段脚本
fresh; open /Applications/Mini-plist.app; sleep 2; old=$(pgrep -x mini); rm -f /tmp/mini/plist.txt
/bin/sh -c 'n=0; while kill -0 "$1" 2>/dev/null; do [ $n -lt "$4" ] || exit 0; sleep 0.1; n=$((n+1)); done; exec "$3" -n "$2"' sh "$old" /Applications/Mini-plist.app /usr/bin/open 600 &
sleep 0.5; kill "$old"; check "reopened after a permission" plist 0
fresh; FROM_CALLER=yes open -n /Applications/Mini-plain.app; sleep 2.5; echo "open passes the caller's environment: $(says plain)"
# 我们的程序打开网页、文件夹走的是 NSWorkspace：别人的程序会不会带上我们的变量
fresh; open /Applications/Mini-plist.app --args opens /Applications/Mini-plain.app; check "another program opened by ours" plain "(unset)"
echo "::endgroup::"

echo "::group::restarting itself and the menu bar icon"
fresh; open /Applications/Mini-plain.app; open /Applications/Mini-plist.app; open /Applications/Mini-exec.app; open /Applications/Mini-both.app; sleep 5
for n in plain plist exec both; do echo "--- $n"; cat /tmp/mini/$n.txt; done
screencapture -x shots/bar_opened.png
./probe none > /dev/null; log show --last 1m --style compact --predicate 'eventMessage CONTAINS[c] "pid version"' 2>/dev/null | cut -c1-260 | tail -8
fresh; for n in plain plist exec both; do /Applications/Mini-$n.app/Contents/MacOS/mini & done; sleep 5
screencapture -x shots/bar_direct.png; for n in plain exec; do echo "--- $n, started from the shell"; cat /tmp/mini/$n.txt; done
echo "::endgroup::"

echo "::group::start at login"
fresh
LW=/System/Library/CoreServices/loginwindow.app/Contents/MacOS/loginwindow
echo "loginwindow uses: $(nm -u $LW 2>/dev/null | grep -iE 'LSOpen|LSLaunch|LSApplication|OpenConfiguration|BTM|posix_spawn' | tr -s ' \n' ' ')"
strings - $LW 2>/dev/null | grep -iE 'login ?item|openApplicationAtURL|LSOpen' | sort -u | head -30
T=tester; U=599
sudo dscl . -create /Users/$T; sudo dscl . -create /Users/$T UserShell /bin/zsh; sudo dscl . -create /Users/$T RealName Tester; sudo dscl . -create /Users/$T UniqueID $U
sudo dscl . -create /Users/$T PrimaryGroupID 20; sudo dscl . -create /Users/$T NFSHomeDirectory /Users/$T; sudo dscl . -passwd /Users/$T ""; echo "empty password: $?"
sudo createhomedir -c -u $T > /dev/null 2>&1; sudo mkdir -p /Users/$T/Library/Preferences; sudo touch /Users/$T/.skipbuddy
V=$(sw_vers -productVersion); B=$(sw_vers -buildVersion)
for k in DidSeeCloudSetup DidSeeSiriSetup DidSeePrivacy DidSeeTouchIDSetup DidSeeAppearanceSetup DidSeeScreenTime DidSeeAccessibility DidSeeApplePaySetup DidSeeTrueTone DidSeeActivationLock DidSeeSyncSetup DidSeeSyncSetup2 DidSeeTermsOfAddress DidSeeIntelligence DidSeeLockdownMode; do
  sudo defaults write /Users/$T/Library/Preferences/com.apple.SetupAssistant $k -bool true; done
for k in LastSeenCloudProductVersion LastPreLoginTasksPerformedVersion LastSeenDiagnosticsProductVersion; do sudo defaults write /Users/$T/Library/Preferences/com.apple.SetupAssistant $k "$V"; done
for k in LastSeenBuddyBuildVersion LastPreLoginTasksPerformedBuild; do sudo defaults write /Users/$T/Library/Preferences/com.apple.SetupAssistant $k "$B"; done
sudo chown -R $T:staff /Users/$T
who; sudo launchctl asuser $U sudo -u $T /Applications/Mini-plist.app/Contents/MacOS/mini register
sudo sfltool dumpbtm 2>/dev/null | grep -A14 -i "mini-plist\|local.mini.plist" | head -40
rm -f /tmp/mini/*.txt; ./switch $U
for i in $(seq 60); do grep -q "uid $U" /tmp/mini/plist.txt 2>/dev/null && break; sleep 1; done
echo "after $i s"; who; stat -f 'console: %Su' /dev/console; cat /tmp/mini/plist.txt 2>/dev/null || echo "not started"
ps -axo pid,ppid,user,lstart,command | grep -iE "$T|mini" | grep -v grep | cut -c1-170 | head -40
if grep -q "uid $U.*MallocLargeCache=0" /tmp/mini/plist.txt 2>/dev/null; then echo "OK: start at login carries it"
elif grep -q "uid $U" /tmp/mini/plist.txt 2>/dev/null; then echo "BAD: start at login does not carry it"; else echo "INFO: no login start seen"; fi
sudo launchctl print gui/$U 2>/dev/null | grep -i mini | head; sudo screencapture -x shots/after_switch.png 2>/dev/null
echo "::endgroup::"
exit 0
