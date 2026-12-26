#!/bin/bash
# 旧版（不带）在原位置换成新版（带）之后，打开时带不带变量：两份的文件夹时间一样、不一样（真实升级），以及用访达换
source .github/mac/real.sh; settings
A=/Applications/jietuba.app; SRC="$HOME/Desktop/src"; mkdir -p "$SRC"
go() { # 说明
  local k; P=; open $A; for k in $(seq 40); do P=$(pgrep -n -x jietuba); [ -n "$P" ] && break; sleep 0.25; done; sleep 1.5; V=$(variable $P); echo "  $1: $V from $(ps -o comm= -p $P)"; quit; sleep 0.3; }
source_of() { rm -rf "$SRC/$1"; mkdir -p "$SRC/$1"; ditto /Applications/$2/jietuba.app "$SRC/$1/jietuba.app"; touch -t $3 "$SRC/$1/jietuba.app"; } # old|new with|without 时间
upgrade() { # 说明 旧的时间 新的时间 ditto|finder 应当是什么
  echo "== $1"; source_of old without $2; source_of new with $3; rm -rf $A; ditto "$SRC/old/jietuba.app" $A; go old; [ "$V" = unset ] || bad "$1: the old one carries $V"
  if [ $4 = ditto ]; then rm -rf $A; ditto "$SRC/new/jietuba.app" $A
  else perl -e 'alarm 40; exec @ARGV' osascript -e "tell application \"Finder\" to duplicate (POSIX file \"$SRC/new/jietuba.app\" as alias) to (POSIX file \"/Applications/\" as alias) with replacing" 2>&1 | cut -c1-160; fi
  echo "  installed: $(stat -f '%Sm' $A), $(plutil -extract LSEnvironment json -o - $A/Contents/Info.plist 2>&1 | cut -c1-60)"; go "new, first"; [ "$V" = "$5" ] && good "$1: as expected" || bad "$1: $V"; go "new, second"; }
upgrade "the same folder time" 202612010101.01 202612010101.01 ditto unset
upgrade "a later folder time" 202612020202.02 202612050505.05 ditto MallocLargeCache=0
upgrade "a later folder time, in Finder" 202612060606.06 202612070707.07 finder MallocLargeCache=0
screencapture -x shots/end.png; finish
