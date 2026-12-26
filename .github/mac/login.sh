#!/bin/bash
# 第二个用户真正登录一次：开机自启（SMAppService）和“重新打开窗口”启动的程序带不带这个变量。
source .github/mac/bundles.sh
bundle plist "" yes; bundle tal "" yes
clang -fobjc-arc -framework Foundation -o switch .github/mac/switch.m || exit 1
sudo clang -fobjc-arc -framework Cocoa -o /Users/Shared/lw .github/mac/lw.m || exit 1
sudo codesign --force --sign - /Users/Shared/lw 2>/dev/null
ps -axo pid,ppid,user,command | grep -iE 'hosted-compute|provisioner|Runner\.' | grep -v grep | cut -c1-140
T=tester; U=599; H=/Users/$T
sudo dscl . -create $H; sudo dscl . -create $H UserShell /bin/zsh; sudo dscl . -create $H RealName Tester; sudo dscl . -create $H UniqueID $U
sudo dscl . -create $H PrimaryGroupID 20; sudo dscl . -create $H NFSHomeDirectory $H; sudo dscl . -passwd $H aaaa; echo "password set: $?"
sudo createhomedir -c -u $T > /dev/null 2>&1; sudo mkdir -p $H/Library/Preferences; sudo touch $H/.skipbuddy
V=$(sw_vers -productVersion); B=$(sw_vers -buildVersion); A=$H/Library/Preferences/com.apple.SetupAssistant
for k in DidSeeCloudSetup DidSeeSiriSetup DidSeePrivacy DidSeeTouchIDSetup DidSeeAppearanceSetup DidSeeScreenTime DidSeeAccessibility DidSeeApplePaySetup DidSeeTrueTone DidSeeActivationLock DidSeeSyncSetup DidSeeSyncSetup2 DidSeeTermsOfAddress DidSeeIntelligence DidSeeLockdownMode; do sudo defaults write $A $k -bool true; done
for k in LastSeenCloudProductVersion LastPreLoginTasksPerformedVersion LastSeenDiagnosticsProductVersion; do sudo defaults write $A $k "$V"; done
for k in LastSeenBuddyBuildVersion LastPreLoginTasksPerformedBuild; do sudo defaults write $A $k "$B"; done
sudo chown -R $T:staff $H
sudo launchctl asuser $U sudo -u $T /Applications/Mini-plist.app/Contents/MacOS/mini register
sudo -u $T defaults -currentHost write com.apple.loginwindow TALAppsToRelaunchAtLogin -array '<dict><key>BackgroundState</key><integer>2</integer><key>BundleID</key><string>local.mini.tal</string><key>Hide</key><false/><key>Path</key><string>/Applications/Mini-tal.app</string></dict>'
sudo -u $T defaults write com.apple.loginwindow TALLogoutSavesState -bool true
for s in kTCCServiceAccessibility kTCCServicePostEvent kTCCServiceListenEvent kTCCServiceScreenCapture; do
  sudo sqlite3 "/Library/Application Support/com.apple.TCC/TCC.db" "insert or replace into access(service,client,client_type,auth_value,auth_reason,auth_version,flags) values('$s','/Users/Shared/lw',1,2,4,1,0)" || echo "grant $s failed"; done; sudo killall tccd
sudo tee /Library/LaunchAgents/local.mini.lw.plist > /dev/null <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict><key>Label</key><string>local.mini.lw</string><key>LimitLoadToSessionType</key><string>LoginWindow</string>
<key>ProgramArguments</key><array><string>/Users/Shared/lw</string></array><key>RunAtLoad</key><true/>
<key>StandardOutPath</key><string>/tmp/mini/lw.log</string><key>StandardErrorPath</key><string>/tmp/mini/lw.log</string></dict></plist>
EOF
sudo chown root:wheel /Library/LaunchAgents/local.mini.lw.plist; rm -f /tmp/mini/*.txt
date; ./switch $T
for i in $(seq 75); do grep -q "uid $U" /tmp/mini/plist.txt 2>/dev/null && break; sleep 1; done; sleep 6
echo "after $i s, console: $(stat -f '%Su' /dev/console)"; who; echo "--- typing"; cat /tmp/mini/lw.log 2>/dev/null
for n in plist tal; do echo "--- $n"; cat /tmp/mini/$n.txt 2>/dev/null || echo "not started"; done
for n in plist tal; do if grep -q "uid $U.*MallocLargeCache=0" /tmp/mini/$n.txt 2>/dev/null; then echo "OK: $n started at login carries it"
  elif grep -q "uid $U" /tmp/mini/$n.txt 2>/dev/null; then echo "BAD: $n started at login does not carry it"; else echo "INFO: $n was not started at login"; fi; done
sudo launchctl asuser $U sudo -u $T screencapture -x /tmp/mini/session.png 2>&1 | head -2
log show --last 3m --style compact --predicate 'process == "loginwindow" AND (eventMessage CONTAINS[c] "login item" OR eventMessage CONTAINS "LSOpen" OR eventMessage CONTAINS "Mini")' 2>/dev/null | cut -c1-260 | tail -30
sudo cp /tmp/mini/*.png /tmp/mini/lw.log shots/ 2>/dev/null; sudo chown -R "$(whoami)" shots
exit 0
