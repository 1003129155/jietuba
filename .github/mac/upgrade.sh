#!/bin/bash
# 旧版（没有开关）在 /Applications 里原地换成新版（有开关）之后，打开时带不带变量；换法不同各试一遍
mkdir -p shots /tmp/mini /tmp/v/old /tmp/v/new; chmod 777 /tmp/mini
echo "$(sw_vers | tr '\n' ' ') $(uname -m)"
clang -fobjc-arc -framework Cocoa -framework ServiceManagement -o /tmp/v/mini .github/mac/mini.m || exit 1
LS=/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister
make() { # old|new 名字 版本 with|without
  local app="/tmp/v/$1/Mini-$2.app" extra=""; rm -rf "$app"; mkdir -p "$app/Contents/MacOS"
  [ "$4" = with ] && extra="<key>LSEnvironment</key><dict><key>MallocLargeCache</key><string>0</string></dict>"
  cat > "$app/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict><key>CFBundleIdentifier</key><string>local.mini.$2</string><key>CFBundleName</key><string>Mini-$2</string>
<key>CFBundleExecutable</key><string>mini</string><key>CFBundlePackageType</key><string>APPL</string><key>CFBundleVersion</key><string>$3</string><key>CFBundleShortVersionString</key><string>$3</string>
<key>LSUIElement</key><true/><key>LSMinimumSystemVersion</key><string>14.0</string>$extra</dict></plist>
EOF
  cp /tmp/v/mini "$app/Contents/MacOS/mini"; codesign --force --sign - "$app" 2>/dev/null; }
run() { # 名字 说明：经系统打开一次，看它带没带
  local k; rm -f /tmp/mini/$1.txt; open "/Applications/Mini-$1.app"; for k in $(seq 40); do [ -s /tmp/mini/$1.txt ] && break; sleep 0.25; done
  R=$(head -1 /tmp/mini/$1.txt 2>/dev/null | grep -o 'MallocLargeCache=[^ ]*' || echo "not started"); echo "  $2: $R"; pkill -x mini; sleep 1; }
time_of() { stat -f %m "$1"; }
upgrade() { # 名字 新版本号 same|own（文件夹时间照旧版的，还是自己的） ditto|finder
  echo "$1: version 1 -> $2, folder time $3, replaced by $4"
  make old $1 1 without; rm -rf /Applications/Mini-$1.app; ditto /tmp/v/old/Mini-$1.app /Applications/Mini-$1.app; run $1 "old"; run $1 "old again"
  sleep 1; make new $1 $2 with; [ $3 = same ] && touch -r /tmp/v/old/Mini-$1.app /tmp/v/new/Mini-$1.app; echo "  folder times: old $(time_of /Applications/Mini-$1.app) new $(time_of /tmp/v/new/Mini-$1.app)"
  if [ $4 = finder ]; then perl -e 'alarm 25; exec @ARGV' osascript -e "tell application \"Finder\" to duplicate (POSIX file \"/tmp/v/new/Mini-$1.app\" as alias) to folder \"Applications\" of startup disk with replacing" 2>&1 | cut -c1-160
  else rm -rf /Applications/Mini-$1.app; ditto /tmp/v/new/Mini-$1.app /Applications/Mini-$1.app; fi
  echo "  installed: version $(plutil -extract CFBundleVersion raw /Applications/Mini-$1.app/Contents/Info.plist), $(plutil -extract LSEnvironment json -o - /Applications/Mini-$1.app/Contents/Info.plist 2>&1 | cut -c1-60)"
  run $1 "new, first start"; run $1 "new, second start"; sleep 4; run $1 "new, later"
  [ "$R" = MallocLargeCache=0 ] || { $LS -f /Applications/Mini-$1.app; run $1 "new, registered again"; }; }
upgrade a 1 same ditto
upgrade b 1 own ditto
upgrade c 2 same ditto
upgrade d 2 own ditto
upgrade e 2 own finder
screencapture -x shots/end.png; exit 0
