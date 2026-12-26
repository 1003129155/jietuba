#!/bin/bash
# C++ 测试（ctest）和 Rust 测试；每套打印 OK/BAD 和通过/失败/跳过数
mkdir -p shots/reports build/test_reports
# The build folder is reused between runs on a resident machine
rm -f build/test_reports/*
bad=0
say() { echo "$1: $2"; [ "$1" = BAD ] && bad=1; }
user_files() { ls -d "$HOME/Library/Application Support/Jietuba" "$HOME/Library/Preferences/"*[Jj]ietuba* "$HOME/Desktop/"* "$HOME/Pictures/"* 2>/dev/null; }
user_files > before.txt
# A test function stuck for two minutes ends with a stack dump instead of running into ctest's limit.
export QTEST_FUNCTION_TIMEOUT=120000

ONLY=$(cat .github/mac/only.txt 2>/dev/null)   # 正则；空就全跑
names=$(ctest --test-dir build -N ${ONLY:+-R "$ONLY"} | sed -n 's/^ *Test *#[0-9]*: //p')
ctest --test-dir build ${ONLY:+-R "$ONLY"} -j "$(sysctl -n hw.ncpu)" --timeout 600 > shots/ctest.log 2>&1
# 系统的崩溃报告：崩溃线程的调用栈
sleep 5; for f in "$HOME/Library/Logs/DiagnosticReports/"jietuba*.ips; do [ -f "$f" ] || continue; cp "$f" shots/; python3 - "$f" <<'PY'
import json,sys
t=open(sys.argv[1]).read().split('\n',1); d=json.loads(t[1]); im=d['usedImages']
print('---- crash', d.get('procName'), d.get('exception',{}).get('signal'), d.get('exception',{}).get('subtype',''), json.dumps(d.get('asi',{}))[:300])
for th in d['threads']:
    if th.get('triggered'):
        for fr in th['frames'][:28]: print('   ', im[fr['imageIndex']].get('name'), fr.get('symbol','?')[:150], fr.get('sourceFile',''), fr.get('sourceLine',''))
PY
done
cp build/test_reports/* shots/reports/ 2>/dev/null
for t in $names; do
    f="build/test_reports/$t.txt"
    totals=$(grep -a '^Totals:' "$f" 2>/dev/null | tail -1 | sed 's/^Totals: //; s/, [0-9]*ms$//; s/, 0 blacklisted//')
    if grep -aqE "Test +#[0-9]+: $t \.+ +Passed" shots/ctest.log; then
        say OK "$t ${totals}"
    else
        say BAD "$t ${totals:-no report} [$(grep -aE "Test +#[0-9]+: $t " shots/ctest.log | sed 's/.*\.\.\.*//' | tr -s ' ' | head -1)]"
    fi
done
grep -aE 'tests passed|tests failed|Total Test time' shots/ctest.log

echo "---- failures ----"
for f in build/test_reports/*.txt; do
    n=$(basename "$f" .txt)
    grep -a -A4 -E '^(FAIL!|QFATAL|XPASS)' "$f" | sed "s/^/$n| /" | head -60
    if grep -aq "$n \.*[^0-9]*\(Timeout\|Exception\|aborted\|killed\)" shots/ctest.log; then tail -40 "$f" | sed "s/^/$n| tail: /"; fi
    grep -aq '^Totals:' "$f" || { echo "$n| (no totals; last lines)"; tail -8 "$f" | sed "s/^/$n| /"; }
done
echo "---- skips ----"
for f in build/test_reports/*.txt; do
    grep -a -A1 '^SKIP ' "$f" | paste -sd' ' - | sed 's/ -- /\n/g' | grep -a 'SKIP' | sed "s/^/$(basename "$f" .txt)| /" | head -80
done > shots/skips.txt
wc -l < shots/skips.txt

user_files > after.txt
if diff before.txt after.txt > shots/userfiles.diff; then say OK "the user's folders are untouched"; else say BAD "tests wrote outside the sandbox"; cat shots/userfiles.diff; fi

echo "---- cargo test (hdrcapture and video_recorder are Windows-only) ----"
[ -n "$ONLY" ] && exit $bad
[ "$(uname -m)" = x86_64 ] && { echo "识别运行库没有 Intel 版，Rust 测试只在 arm 上跑"; exit $bad; }
CARGO_TARGET_DIR="$PWD/build/native/tests" cargo test --locked --workspace --exclude hdrcapture --exclude video_recorder --release --no-fail-fast --manifest-path rust_libs/Cargo.toml > shots/cargo.log 2>&1
rc=$?
grep -aE '^(test result|     Running|running )|FAILED|panicked|^error' shots/cargo.log | grep -av '^running ' | head -80
[ $rc = 0 ] && say OK "cargo test" || { say BAD "cargo test"; grep -a -A12 '^---- ' shots/cargo.log | head -80; }
exit $bad
