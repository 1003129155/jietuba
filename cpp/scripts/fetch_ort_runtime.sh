#!/bin/bash
# Fetches the ONNX Runtime the macOS package ships and unpacks it: libonnxruntime.dylib plus its
# licence files. The wheel Microsoft publishes on PyPI, the source of the Windows DLL as well
# (fetch_ort_runtime.ps1). Prints the path of the library.
# Usage: fetch_ort_runtime.sh OUT_DIR
set -euo pipefail
VERSION=1.24.4
WHEEL=packages/60/69/6c40720201012c6af9aa7d4ecdd620e521bd806dc6269d636fdd5c5aeebe/onnxruntime-1.24.4-cp311-cp311-macosx_14_0_arm64.whl
SHA256=0bdfce8e9a6497cec584aab407b71bf697dac5e1b7b7974adc50bf7533bdb3a2
out=${1:?usage: fetch_ort_runtime.sh OUT_DIR}
if [ -f "$out/libonnxruntime.dylib" ]; then echo "$out/libonnxruntime.dylib"; exit; fi
mkdir -p "$out"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for host in https://files.pythonhosted.org https://pypi.tuna.tsinghua.edu.cn https://mirrors.aliyun.com/pypi; do
    curl -fsSL --retry 3 -o "$work/wheel.zip" "$host/$WHEEL" || continue
    [ "$(shasum -a 256 "$work/wheel.zip" | cut -d' ' -f1)" = "$SHA256" ] && break
    rm -f "$work/wheel.zip"
done
[ -f "$work/wheel.zip" ] || { echo "error: no address gave the expected ONNX Runtime wheel" >&2; exit 1; }
unzip -o -q -j "$work/wheel.zip" "onnxruntime/capi/libonnxruntime.$VERSION.dylib" onnxruntime/LICENSE onnxruntime/ThirdPartyNotices.txt -d "$work"
cp "$work/LICENSE" "$out/onnxruntime-LICENSE.txt"
cp "$work/ThirdPartyNotices.txt" "$out/onnxruntime-ThirdPartyNotices.txt"
cp "$work/libonnxruntime.$VERSION.dylib" "$out/libonnxruntime.dylib"
echo "$out/libonnxruntime.dylib"
