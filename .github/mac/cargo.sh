#!/bin/bash
mkdir -p shots; bad=0
say() { echo "$1: $2"; if [ "$1" = BAD ]; then bad=1; fi; }
CARGO_TARGET_DIR="$PWD/build/native/tests" cargo test --locked --workspace --exclude hdrcapture --exclude video_recorder --release --no-fail-fast --manifest-path rust_libs/Cargo.toml > shots/cargo.log 2>&1
rc=$?
grep -aE '^(test result|     Running|running )|FAILED|panicked|^error' shots/cargo.log | grep -av '^running ' | head -80
[ $rc = 0 ] && say OK "cargo test" || { say BAD "cargo test"; grep -a -A12 '^---- ' shots/cargo.log | head -80; }
exit $bad
