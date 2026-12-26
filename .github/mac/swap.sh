#!/bin/bash
# 旧版（不带）在原位置换成新版（带）之后，打开时带不带变量：别处有没有同一个程序的副本、隔多久换、第几次打开、用访达换
source .github/mac/real.sh; settings
LS=/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister
A=/Applications/jietuba.app; T=/tmp/keep; mkdir -p $T
record() { $LS -dump 2>/dev/null | awk -v p="path: +$A " 'BEGIN { RS = "\n-----+\n" } $0 ~ p' | grep -E "^ *(path|directory|mod date|reg date|rec mod date|version|versionString|inode)|nvironment|Malloc" | sed 's/^/    /' | cut -c1-150 | head -16; }
go() { # 说明 [open 的参数]
  local k; P=; open $2 $A; for k in $(seq 40); do P=$(pgrep -n -x jietuba); [ -n "$P" ] && break; sleep 0.25; done; sleep 1.5; V=$(variable $P); echo "  $1: $V from $(ps -o comm= -p $P)"; quit; sleep 0.3; }
after() { echo "  in the bundle: $(plutil -extract LSEnvironment json -o - $A/Contents/Info.plist 2>&1 | cut -c1-60)"; go "new, first"; [ "$V" = unset ] && record; go "new, second"; go "new, with -n" -n; sleep 8; go "new, later"; [ "$V" = unset ] && { record; $LS -f $A; go "new, registered again"; }; }
swap() { # 说明 隔几秒
  echo "== $1"; rm -rf $A; ditto $OLD $A; go old; sleep $2; rm -rf $A; ditto $NEW $A; after; }
OLD=/Applications/without/jietuba.app; NEW=/Applications/with/jietuba.app
swap "other copies around, at once" 0
swap "other copies around, 6 s later" 6
quit; for v in with without; do $LS -u /Applications/$v/jietuba.app; mkdir -p $T/$v; mv /Applications/$v/jietuba.app $T/$v/kept; done; $LS -u /tmp/app/jietuba.app; rm -rf /tmp/app
OLD=$T/without/kept; NEW=$T/with/kept
swap "the only copy, at once" 0
swap "the only copy, 6 s later" 6
echo "== the only copy, replaced in Finder"; rm -rf $A; ditto $OLD $A; go old; mkdir -p "$HOME/Desktop/new"; ditto $NEW "$HOME/Desktop/new/jietuba.app"
perl -e 'alarm 30; exec @ARGV' osascript -e "tell application \"Finder\" to duplicate (POSIX file \"$HOME/Desktop/new/jietuba.app\" as alias) to (POSIX file \"/Applications/\" as alias) with replacing" 2>&1 | cut -c1-160; screencapture -x shots/finder.png
plutil -extract LSEnvironment json -o /dev/null $A/Contents/Info.plist 2>/dev/null && after || echo "  Finder did not replace it"
finish
