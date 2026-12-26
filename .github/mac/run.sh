#!/bin/bash
# 查系统播放器和视频读写接口的实际表现；只在 CI 的一次性机器上跑。
mkdir -p shots; sw_vers; uname -m; system_profiler SPAudioDataType 2>/dev/null | head -30
clang -fobjc-arc -O1 -mmacosx-version-min=15.0 -framework Cocoa -framework AVFoundation -framework CoreMedia -framework CoreVideo -framework CoreAudio -framework QuartzCore -o avp .github/mac/avp.m || exit 1
time perl -e 'alarm 240; exec @ARGV' ./avp "$PWD/cpp/tests/fixtures/numbered.mp4" 2> shots/err.txt; echo "exit $?"; tail -20 shots/err.txt; cp shot.png shots/ 2>/dev/null; exit 0
