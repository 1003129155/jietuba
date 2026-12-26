# 供各块共用：造几个最小的菜单栏程序
mkdir -p shots /tmp/mini; chmod 777 /tmp/mini
echo "$(sw_vers | tr '\n' ' ') $(uname -m) $(csrutil status) session: $(launchctl managername)"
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
  codesign --force --sign - "$app" 2>/dev/null
}
fresh() { pkill -x mini; sleep 0.7; rm -f /tmp/mini/*.txt; }
