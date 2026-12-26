#!/bin/bash
# Builds jietuba.app and packs it into jietuba-<version>-macos-arm64.dmg. Runs on an Apple silicon Mac
# with Xcode's command line tools, CMake, Ninja, cargo, pwsh and the official Qt for macOS:
#   aqt install-qt mac desktop <version in qt_sdk.ps1> clang_64 -m qtimageformats -O ~/Qt
#   cpp/scripts/package_macos.sh --qt ~/Qt/<version>/macos
#
#   --sign IDENTITY  a code signing identity in the keychain (default: $JIETUBA_SIGN_IDENTITY, else ad-hoc);
#                    new_macos_certificate.ps1 creates the one the published packages use.
#                    A "Developer ID Application" identity also turns on the hardened runtime and, with
#                    credentials in the environment, notarization: NOTARY_KEYCHAIN_PROFILE, or
#                    APPLE_ID, APPLE_TEAM_ID and APPLE_APP_PASSWORD.
#   --build-dir DIR  default cpp/build/macos
#   --out DIR        default cpp/dist/macos
#   --no-lto         no link time optimization
#   --no-updates     leave the updater helper out
set -euo pipefail
trap 'echo "error: line $LINENO: $BASH_COMMAND" >&2' ERR

CPP=$(cd "$(dirname "$0")/.." && pwd)
ROOT=$(dirname "$CPP")
QT=${JIETUBA_QT:-}
IDENTITY=${JIETUBA_SIGN_IDENTITY:--}
BUILD=$CPP/build/macos
OUT=$CPP/dist/macos
LTO=ON
UPDATES=ON
# The minimum system of every binary in the package.
MIN_MACOS=15.0

die() { echo "error: $*" >&2; exit 1; }
step() { echo; echo "== $*"; }

while [ $# -gt 0 ]; do
    case $1 in
        --qt) QT=$2; shift 2 ;;
        --sign) IDENTITY=$2; shift 2 ;;
        --build-dir) BUILD=$2; shift 2 ;;
        --out) OUT=$2; shift 2 ;;
        --no-lto) LTO=OFF; shift ;;
        --no-updates) UPDATES=OFF; shift ;;
        *) die "unknown option $1" ;;
    esac
done

[ "$(uname -s)" = Darwin ] && [ "$(uname -m)" = arm64 ] || die "runs on an Apple silicon Mac"
[ -n "$QT" ] && [ -x "$QT/bin/macdeployqt" ] || die "give the official Qt for macOS with --qt or JIETUBA_QT"
QT=$(cd "$QT" && pwd)
case $QT in /opt/homebrew/*|/usr/local/Cellar/*) die "Homebrew's Qt is built for this system only; use the official one" ;; esac
for tool in cmake ninja cargo pwsh python3 codesign hdiutil; do
    command -v $tool > /dev/null || die "$tool is not installed"
done
VERSION=$(head -n 1 "$ROOT/VERSION" | tr -d '[:space:]')
mkdir -p "$BUILD" "$OUT"
BUILD=$(cd "$BUILD" && pwd)
OUT=$(cd "$OUT" && pwd)

step "ONNX Runtime"
ORT=$BUILD/onnxruntime
bash "$CPP/scripts/fetch_ort_runtime.sh" "$ORT"

step "Build (Release, arm64, LTO $LTO, updater $UPDATES)"
cmake -S "$CPP" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=$MIN_MACOS -DCMAKE_PREFIX_PATH="$QT" -DBUILD_TESTING=OFF \
    -DJIETUBA_MAC_PACKAGE=ON -DCMAKE_INTERPROCEDURAL_OPTIMIZATION=$LTO -DJIETUBA_UPDATES=$UPDATES
cmake --build "$BUILD" --target jietuba_cpp

step "Deploy Qt"
STAGE=$OUT/stage
APP=$STAGE/jietuba.app
CONTENTS=$APP/Contents
rm -rf "$STAGE"
mkdir -p "$STAGE"
ditto "$BUILD/jietuba.app" "$APP"
# Its complaints about optional plugins' libraries are moot: those plugins are removed below, and
# the reference check at the end fails on anything left unresolved.
"$QT/bin/macdeployqt" "$APP" -verbose=1
# What a widgets program without networking uses: the platform, the style, SVG icons and the
# image formats it opens and saves.
KEEP=" platforms/libqcocoa.dylib styles/libqmacstyle.dylib iconengines/libqsvgicon.dylib imageformats/libqgif.dylib \
imageformats/libqico.dylib imageformats/libqjpeg.dylib imageformats/libqsvg.dylib imageformats/libqtiff.dylib imageformats/libqwebp.dylib "
(cd "$CONTENTS/PlugIns" && find . -type f -name '*.dylib' | sed 's|^\./||') | while read -r plugin; do
    case $KEEP in *" $plugin "*) ;; *) rm "$CONTENTS/PlugIns/$plugin" ;; esac
done
find "$CONTENTS/PlugIns" -type d -empty -delete
for plugin in $KEEP; do [ -f "$CONTENTS/PlugIns/$plugin" ] || die "Qt plugin $plugin was not deployed"; done

machos() {
    find "$APP" -type f -print0 | while IFS= read -r -d '' f; do
        case $(file -b "$f") in Mach-O*) printf '%s\n' "$f" ;; esac
    done
}

# The official Qt is universal.
machos | while read -r f; do
    [ "$(lipo -archs "$f")" = arm64 ] || { lipo "$f" -thin arm64 -output "$f.thin" && cat "$f.thin" > "$f" && rm "$f.thin"; }
done
# A library's first reference is its own name, not a dependency.
refs() { otool -L "$1" | tail -n +2 | awk -v own="$(otool -D "$1" | tail -n +2)" '$1 != own { print $1 }'; }
# Frameworks and libraries that only removed plugins needed.
while :; do
    used=$(machos | while read -r f; do refs "$f"; done | sed 's|.*/||' | sort -u)
    removed=
    for item in "$CONTENTS"/Frameworks/*; do
        [ -e "$item" ] || continue
        name=$(basename "$item" .framework)
        printf '%s\n' "$used" | grep -x "$name" > /dev/null || { echo "unused: $(basename "$item")"; rm -rf "$item"; removed=1; }
    done
    [ -n "$removed" ] || break
done

# The build's search paths into the Qt folder stay out of the package.
machos | while read -r f; do
    otool -l "$f" | awk '/LC_RPATH/ { rpath = 1 } rpath && $1 == "path" { print $2; rpath = 0 }' | while read -r path; do
        case $path in @*) ;; *) install_name_tool -delete_rpath "$path" "$f" 2> /dev/null ;; esac
    done
done
strip -x "$CONTENTS/MacOS/jietuba"

step "Files of the package"
cp "$ORT/libonnxruntime.dylib" "$CONTENTS/Frameworks/"
mkdir -p "$CONTENTS/Resources/models"
# The default PP-OCR models, as in the Windows full package.
cp "$ROOT/models/PP-OCRv6_det_small.onnx" "$ROOT/models/PP-OCRv6_rec_small.onnx" "$CONTENTS/Resources/models/"

LICENSES=$CONTENTS/Resources/licenses
cp "$ROOT/LICENSE" "$CPP/THIRD-PARTY-NOTICES.md" "$CONTENTS/Resources/"
cp -R "$CPP/licenses" "$LICENSES"
# QtDBus is in the package only on macOS.
cp "$CPP/resources/macos/licenses/qt/"*.txt "$LICENSES/qt/"
rm "$LICENSES/windows-capture-LICENSE.txt"
for name in lucide tabler-icons snow-draw-engine oneocr; do cp "$ROOT/licenses/$name-LICENSE.txt" "$LICENSES/"; done
cp "$ORT/onnxruntime-LICENSE.txt" "$ORT/onnxruntime-ThirdPartyNotices.txt" "$LICENSES/"
# The notices of the crates a macOS build links, which differ from the Windows ones.
cp "$CPP/resources/macos/licenses/rust-THIRD-PARTY-NOTICES.txt" "$LICENSES/"
[ $UPDATES = OFF ] || cp "$CPP/resources/macos/licenses/updater-THIRD-PARTY-NOTICES.txt" "$LICENSES/"
cp "$BUILD/zxing-cpp-LICENSE.txt" "$LICENSES/"
# Qt files named as in the SDK's SBOM.
sbom_name() { grep -h -E "^FileName: \./$1\$" "$QT"/sbom/*.spdx | awk 'NR == 1 { print $2 }'; }
qt_files=
for f in "$CONTENTS"/Frameworks/*.framework; do
    n=$(basename "$f" .framework)
    name=$(sbom_name "lib/$n\.framework/(.*/)?$n")
    [ -n "$name" ] || die "$n is not in the Qt SBOM"
    qt_files="$qt_files$name"$'\n'
done
for n in $(cd "$CONTENTS/PlugIns" && find . -name '*.dylib' | sed 's|^\./||'); do qt_files="$qt_files./plugins/$n"$'\n'; done
qt_files=${qt_files%$'\n'}
QT_FILES="$qt_files" pwsh -NoProfile -Command "& '$CPP/scripts/qt_notices.ps1' -QtRoot '$QT' -Files (\$env:QT_FILES -split '\n') -LicenseDir '$LICENSES/qt' -Output '$LICENSES/qt-THIRD-PARTY-NOTICES.txt'"

step "Sign ($IDENTITY)"
xattr -cr "$APP"
options=(--force --sign "$IDENTITY")
runtime=()
entitlements=()
case $IDENTITY in
    "Developer ID Application"*)
        options+=(--timestamp)
        runtime=(--options runtime)
        # Without them the hardened runtime keeps the microphone and the camera from the program.
        entitlements=(--entitlements "$CPP/resources/macos/entitlements.plist") ;;
    *) options+=(--timestamp=none) ;;
esac
# Inside out: a bundle's signature covers the signatures within it.
find "$CONTENTS/Frameworks" "$CONTENTS/PlugIns" -type f -name '*.dylib' -print0 | while IFS= read -r -d '' f; do codesign "${options[@]}" "$f"; done
for f in "$CONTENTS"/Frameworks/*.framework; do codesign "${options[@]}" "$f"; done
for f in "$CONTENTS"/Helpers/*; do
    if [ -f "$f" ]; then codesign "${options[@]}" ${runtime[@]+"${runtime[@]}"} "$f"; fi
done
codesign "${options[@]}" ${runtime[@]+"${runtime[@]}"} ${entitlements[@]+"${entitlements[@]}"} "$APP"
codesign --verify --deep --strict --verbose=2 "$APP"

step "Check the binaries"
problems=0
while read -r f; do
    short=${f#"$APP"/}
    outside=$(refs "$f" | grep -vE '^(@rpath|@executable_path|@loader_path|/usr/lib|/System/Library)/' || true)
    [ -z "$outside" ] || { echo "$short depends on $outside"; problems=1; }
    rpaths=$(otool -l "$f" | awk '/LC_RPATH/ { rpath = 1 } rpath && $1 == "path" { print $2; rpath = 0 }' | grep -v '^@' || true)
    [ -z "$rpaths" ] || { echo "$short searches $rpaths"; problems=1; }
    for name in $(refs "$f" | sed -n 's|^@rpath/||p'); do
        [ -e "$CONTENTS/Frameworks/$name" ] || { echo "$short misses $name"; problems=1; }
    done
    minos=$(vtool -show-build "$f" | awk '($1 == "minos" || $1 == "version") && !found { print $2; found = 1 }')
    [ -n "$minos" ] && [ "$(printf '%s\n%s\n' "$minos" $MIN_MACOS | sort -V | tail -n 1)" = $MIN_MACOS ] || { echo "$short needs macOS $minos"; problems=1; }
    [ "$(lipo -archs "$f")" = arm64 ] || { echo "$short is $(lipo -archs "$f")"; problems=1; }
done < <(machos)
[ $problems = 0 ] || die "the package would not run elsewhere"
echo "$(machos | wc -l | tr -d ' ') binaries: arm64, macOS $MIN_MACOS or older, nothing outside the package and the system"

notarize=()
case $IDENTITY in
    "Developer ID Application"*)
        if [ -n "${NOTARY_KEYCHAIN_PROFILE:-}" ]; then
            notarize=(--keychain-profile "$NOTARY_KEYCHAIN_PROFILE")
        elif [ -n "${APPLE_ID:-}" ] && [ -n "${APPLE_TEAM_ID:-}" ] && [ -n "${APPLE_APP_PASSWORD:-}" ]; then
            notarize=(--apple-id "$APPLE_ID" --team-id "$APPLE_TEAM_ID" --password "$APPLE_APP_PASSWORD")
        fi ;;
esac
# Notarizes a file and attaches the ticket to it, so the first start needs no network.
submit() {
    xcrun notarytool submit "$1" "${notarize[@]}" --wait | tee "$OUT/notary.log"
    grep -q 'status: Accepted' "$OUT/notary.log" || die "notarization of $1 was refused; see notarytool log"
}
if [ ${#notarize[@]} -gt 0 ]; then
    step "Notarize the application"
    ditto -c -k --keepParent "$APP" "$OUT/notarize.zip"
    submit "$OUT/notarize.zip"
    rm "$OUT/notarize.zip"
    xcrun stapler staple "$APP"
else
    echo "Not notarized: needs a Developer ID identity and notary credentials."
fi

step "Disk image"
DMG=$OUT/jietuba-$VERSION-macos-arm64.dmg
RW=$OUT/rw.dmg
rm -f "$DMG" "$RW"
ln -s /Applications "$STAGE/Applications"
[ ! -e /Volumes/jietuba ] || die "eject the volume /Volumes/jietuba first"
hdiutil create -quiet -volname jietuba -srcfolder "$STAGE" -fs HFS+ -format UDRW -size 400m "$RW"
hdiutil attach -quiet -noautoopen -readwrite "$RW"
# The window's layout is Finder's to write; without a Finder session the image still installs.
perl -e 'alarm 60; exec @ARGV' osascript <<'EOF' || echo "warning: the disk image window was not laid out"
tell application "Finder"
    tell disk "jietuba"
        open
        set current view of container window to icon view
        set toolbar visible of container window to false
        set statusbar visible of container window to false
        set bounds of container window to {300, 200, 840, 560}
        set options to icon view options of container window
        set arrangement of options to not arranged
        set icon size of options to 112
        set text size of options to 13
        set position of item "jietuba.app" of container window to {140, 160}
        set position of item "Applications" of container window to {400, 160}
        close
        open
        delay 1
        close
    end tell
end tell
EOF
sync
for i in 1 2 3 4 5 6; do hdiutil detach -quiet /Volumes/jietuba && break; [ $i = 6 ] && die "cannot detach the volume"; sleep 2; done
hdiutil convert -quiet "$RW" -format ULMO -o "$DMG"
rm "$RW" "$STAGE/Applications"
if [ "$IDENTITY" != - ]; then codesign "${options[@]}" "$DMG"; fi
if [ ${#notarize[@]} -gt 0 ]; then
    step "Notarize the disk image"
    submit "$DMG"
    xcrun stapler staple "$DMG"
fi

step "Sizes (KB)"
for part in . MacOS Frameworks Frameworks/* PlugIns Resources Resources/models Resources/licenses Helpers; do
    [ ! -e "$CONTENTS/$part" ] || (cd "$CONTENTS" && du -sk "$part")
done
ls -l "$DMG"
echo "Ready: $DMG"
if [ "$IDENTITY" = - ]; then
    echo "warning: ad-hoc signed. macOS takes every update of such a package for another program, and screen" >&2
    echo "         recording and the other permissions have to be granted again. Sign with --sign IDENTITY." >&2
fi
