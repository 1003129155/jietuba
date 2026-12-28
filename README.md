<div align="center">

<img src="svg/%E6%89%98%E7%9B%98.svg" width="128" alt="jietuba logo" />

# jietuba

**Screenshot, Screen Drawing, OCR, Pin, Translation & Clipboard Tool for Windows and macOS**

[![build](https://img.shields.io/github/actions/workflow/status/1003129155/jietuba/cpp.yml?branch=master2&label=build&style=flat-square)](https://github.com/1003129155/jietuba/actions/workflows/cpp.yml) [![license](https://img.shields.io/github/license/1003129155/jietuba?style=flat-square)](LICENSE) [![release](https://img.shields.io/github/v/release/1003129155/jietuba?style=flat-square)](https://github.com/1003129155/jietuba/releases/latest) ![platform](https://img.shields.io/badge/Windows-x64%20%7C%20ARM64-0078D4?style=flat-square) ![platform](https://img.shields.io/badge/macOS%2015%2B-Apple%20silicon-000000?style=flat-square)

[Download for Windows and macOS](https://github.com/1003129155/jietuba/releases/latest) · [Build from Source](#source-setup) · [Development and Tests](#development)

[简体中文](README_zh-CN.md) | [繁體中文](README_zh-TW.md) | **English** | [日本語](README_JA.md) | [한국어](README_KO.md)

</div>

## Overview

jietuba is a free, open-source screenshot and productivity tool for Windows and macOS, bringing screenshot annotation, screen drawing, OCR, translation, pinning, recording and clipboard history together. Screenshots, pins and the clipboard are connected, so anything you capture is easy to find again and reuse.

## Screenshot ⇄ pin ⇄ clipboard, seamlessly connected

Send a capture to history and pin it back to the screen in one click. Keep annotating, extract text and copy it back to the clipboard: three tools working together in one smooth flow.

- **A full screenshot toolkit, a smooth experience**: snap to windows and controls, with more than a dozen annotation tools at hand, plus four-way scrolling capture, auto-scroll, multiple monitors, mixed DPI and, on Windows, HDR capture.
- **Pin anything**: keep what you need on screen in one click: text, images or files. Zoom, annotate, grab text and translate as you work.
- **Clipboard: record everything**: not just your own screenshots. Anything copied from any source goes into history. Organize it into groups and favorites, search, filter and drag multiple items out. Find important content whenever you need it, drag anything into the window you want, or pin it on screen.
- **Fast, fluid and light on memory**: deeply optimized for quick responses and smooth operation, even in demanding workflows on low-end computers. On Windows, measured resident memory (working set) drops to around 3 MB when idle and stays low under heavy use as well, and no installation is needed: unzip and run.

It is written in C++ (Qt6), with image processing, clipboard access, the PP-OCR engine and other core parts in Rust, and runs on Windows x86_64 and ARM64, and on macOS 15 or later with Apple silicon. The earlier Python (PySide6) implementation is archived on the [`archive/python`](https://github.com/1003129155/jietuba/tree/archive/python) branch and no longer updated.

## Features

<table>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="Capture and annotation" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/annotate.gif" />
<p><b>Capture and annotation</b><br>Snaps to windows and controls; pen, arrow, number, mosaic, spotlight, watermark and more, all undoable.</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="Clipboard history" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/clipboard.gif" />
<p><b>Clipboard history</b><br>Record everything. Pin anything. Group favorites, search, filter and drag multiple items out. Find what you copied when you need it.</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="Scrolling capture" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/scroll.gif" />
<p><b>Scrolling capture</b><br>Stitches in all four directions, with auto-scroll; scrolling back only repositions, and one click trims the rest.</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="OCR" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/ocr.gif" />
<p><b>OCR</b><br>PP-OCR on Windows and macOS, plus Windows 11 Snipping Tool OCR, all offline; wrapped lines are joined and punctuation tidied. Tables export to Excel.</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="Pins" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/pins.gif" />
<p><b>Pin anything</b><br>One click keeps it on screen, ready to use. Zoom, annotate, grab text and translate without breaking your flow.</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="GIF and MP4 recording" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/record.gif" />
<p><b>GIF / WebP / MP4 recording</b><br>Annotate or show your camera while recording, then play back, trim and show the shortcuts you pressed. MP4 with custom frame rate and bitrate, system audio, microphone and the pointer.</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="Translation" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/translate.gif" />
<p><b>Translation</b><br>Translate selected text with a single shortcut, or a whole screenshot with the translation laid right over the original. Works with DeepL, Google, Azure, Amazon, Baidu, Volcengine, Tencent Cloud, Youdao, DeepSeek and any OpenAI-compatible API, and reads results aloud.</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="Screen drawing" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/draw.gif" />
<p><b>Screen drawing</b><br>Write and annotate directly on screen as you demonstrate. A whiteboard and cursor highlights make presentations and lessons easy to follow.</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="Collage" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/collage.gif" />
<p><b>Collage</b><br>Several pictures in one: stacked, side by side or placed freely, with your own spacing and background. Annotate it, then copy, save or pin the result.</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="Global mouse shortcuts" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/shortcuts.gif" />
<p><b>Global mouse shortcuts</b><br>Hold modifiers and drag to capture, pin, recognize text, translate or scan QR codes / barcodes straight away.</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="Code scanning" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/scan.gif" />
<p><b>Code scanning</b><br>Reads several QR codes and barcodes in a selection at once and marks each one in the picture.</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="Formula recognition" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/formula.gif" />
<p><b>Formula recognition</b><br>Select a formula to get editable LaTeX, recognized offline once its model is downloaded.</p>
</td>
</tr>
</table>

Also: PDF export, watermarks, delayed capture, six interface languages (Simplified and Traditional Chinese, English, Japanese, Korean, Russian).


---

## Download and Run

### Windows

1. Open the [Releases page](https://github.com/1003129155/jietuba/releases/latest) and download the archive ending in `-x64.zip` or `-arm64.zip` for your device. No runtime needs installing.
2. Extract the entire archive and double-click the exe inside.

|  | Full `jietuba_pp-…zip` | Lite `jietuba_lite-…zip` |
|---|---|---|
| Contents | `jietuba_pp.exe` and the `models/` folder beside it (keep both) | A single `jietuba_lite.exe` |
| OCR engines | Snipping Tool OCR + bundled PP-OCR; recognition also works without the system Snipping Tool | Windows 11 Snipping Tool OCR by default; download the [PP-OCR pack](#ppocr-pack) in Settings if needed |
| Best for | Windows 10, or OCR that works out of the box | Windows 11 and a smaller download |

Both packages select an available engine automatically, preferring Windows 11 Snipping Tool OCR and otherwise trying PP-OCR; you can select an engine under **OCR Settings**. Supported languages depend on the engine and model; the bundled PP-OCRv6 small model supports Chinese, English and Japanese. Without the Snipping Tool, or with a version older than 11.2308 (no "Text actions"), Lite needs a working Snipping Tool OCR installation or the PP-OCR pack before it can recognize text.

> [!NOTE]
> Windows may display a warning after you download the program through a browser. If prompted, click **More info**, then **Run anyway**.

> [!WARNING]
> Both packages share settings and clipboard history, so you can switch between them, but do not run both at once: the default hotkeys conflict.

> [!TIP]
> Settings are kept in `%APPDATA%\Jietuba\settings.ini`. Put a `settings.ini` next to the exe (an empty file is enough) and the program uses that one instead, so copying the program folder takes the settings along. Settings that only make sense on this computer, such as the screenshot save folder, the clipboard history location and autostart, stay in the registry; the clipboard history is in `%APPDATA%\pyclipboard` by default and can be moved on the Clipboard page of the settings.

### macOS

Requires macOS 15 or later on a Mac with Apple silicon.

1. Download `jietuba-<version>-macos-arm64.dmg` from the [Releases page](https://github.com/1003129155/jietuba/releases/latest), open it and drag jietuba into Applications.
2. The app is not notarized by Apple, so macOS blocks it the first time you open it. Go to **System Settings → Privacy & Security**, scroll down and click **Open Anyway**.
3. Allow the two permissions jietuba asks for: **Screen & System Audio Recording** for screenshots and recordings, and **Accessibility** for mouse shortcuts, automatic scrolling, showing pressed keys and pasting into other programs. The microphone and the camera are only asked for when you turn them on for a recording.

PP-OCR and its default models are included, so text recognition works right away. Snipping Tool OCR, HDR capture, the File Explorer right-click menu and running as administrator are Windows only.

> [!TIP]
> The default hotkeys are Control + Option (⌃⌥) with 1 to 5. Settings and the clipboard history are in `~/Library/Application Support/Jietuba`; the clipboard history can be moved on the Clipboard page of the settings.

### Updates

On Windows, after installing the first release containing the updater, use **About → Check for Updates → Update and Restart**. It downloads the matching GitHub Release ZIP, replaces only the application EXE, and restarts. Settings, clipboard history, models and other files remain intact. Finish recording, exporting and saving before installation. The last application backup is kept under `.jietuba-update/`; see [updater recovery](rust_libs/updater/README.md). Python builds older than 2.1.8 switch to the C++ build through the one-click update, keeping settings, clipboard history and models.

Automatic updates are on by default: the program checks about a minute after it starts and then once a day, downloads a new release in the background once it has been public for two days, and installs it the next time the program starts. Turn them off in the welcome wizard or under **Other → Updates** in Settings. A manual check is not held back by the two days.

On macOS the program checks in the same way but only tells you that a new version is out: download the new `.dmg` and replace jietuba in Applications. Settings, clipboard history and the permissions you granted are kept.

### Formula recognition (all packages)

Select one formula in a screenshot to get editable LaTeX, recognized offline by Pix2Text-MFR (about 39 MiB, downloaded in **Manage OCR Models**).

<a id="ppocr-pack"></a>

### PP-OCR Pack (Windows Lite)

Lite includes PP-OCR's pre- and post-processing but not ONNX Runtime or models. Download them under **Manage OCR Models** in Settings: models come from ModelScope, with GitHub as a fallback; ONNX Runtime is extracted from Microsoft's `onnxruntime` wheel, using PyPI or a mirror. Downloads are checked against the sizes and hashes in the built-in catalog. Choose from PP-OCRv6, PP-OCRv5 and language-specific recognizers, or add a local ONNX file. Downloading, adding and switching need no restart.

You can also place the files by hand in the `models/` folder beside the exe: `PP-OCRv6_det_small.onnx` and `PP-OCRv6_rec_small.onnx` (both are in the repository's [models/](models/)), plus a CPU-only `onnxruntime.dll` of ONNX Runtime 1.24 or later.

## Code Signing Policy

The Windows release executables, `jietuba_pp.exe` and `jietuba_lite.exe`, are built by GitHub Actions from the C++ source in this repository's [cpp/](cpp/). The release workflow supports code signing through SignPath; signing depends on the build configuration. Check the EXE's digital signature and the notes for that release.

The macOS disk image is built by GitHub Actions from the same source. It is signed with this project's own certificate and is not notarized by Apple.

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

- Committer, reviewer and approver: [@1003129155](https://github.com/1003129155)
- External contributions are submitted as pull requests and merged only after review by the maintainer.

<a id="privacy"></a>

### Privacy

Capture, OCR, annotation, recording and clipboard history are processed and stored on your computer. Apart from automatic updates, which you can turn off, every network feature requires a manual action from you. These features include:

- Everyday capture, OCR recognition and clipboard recording do not require uploading your content. PP-OCR needs local models and ONNX Runtime before recognition.
- Translation sends the text to the service selected in Settings, using the credentials you configure; that service's privacy policy applies. A custom OpenAI-compatible endpoint can also point to a service on your own computer, in which case the text goes to that local endpoint.
- With automatic updates on (the default; turn them off in the welcome wizard or under **Other → Updates** in Settings), the program contacts GitHub once a day to read release information and, on Windows, downloads a release package once it has been public for two days. Checking or installing under **About → Check for Updates** contacts GitHub as well. If GitHub fails several times in a row, a community mirror on Gitee is used instead; every package is checked against this project's signature before it is installed.
- Downloading models or ONNX Runtime in **Manage OCR Models** contacts ModelScope, GitHub, Hugging Face, hf-mirror.com, PyPI or mirrors listed in the built-in catalog. These requests download components; they do not upload images for recognition.
- Testing a translation connection or fetching a model list contacts the service endpoint you configure. Connection tests send fixed sample text; fetching a model list does not send clipboard content.

---

<a id="source-setup"></a>

## Build from Source

### Windows

You need Visual Studio's "Desktop development with C++" workload (including CMake), the Rust MSVC toolchain and the Qt 6.12 MSVC SDK. In PowerShell, from `cpp/`:

```powershell
.\scripts\build_qt.ps1                              # builds the Qt SDK into .sdk/ from Qt's sources with the patches in scripts/qt_patches
.\build.cmd                                         # builds, tests and deploys to dist/Release
```

To use a Qt 6 MSVC x64 SDK of your own, run `.\scripts\build.ps1 -QtRoot C:\Qt\6.12.1\msvc2022_64` (it lacks the changes in scripts/qt_patches); `-SkipTests` skips the tests and `-Configuration Debug` builds Debug, which needs the SDK built with `build_qt.ps1 -WithDebug`. Run `run.cmd` when the build finishes.

The released single-file builds link Qt and the MSVC runtime statically, so neither needs a separate installation. OCR models and ONNX Runtime are described in the component-pack section above. Build the static Qt SDK with `.\scripts\build_qt.ps1 -Static`, then:

```powershell
.\build.cmd -Static          # Lite: dist/Release-static/jietuba_lite.exe
.\build.cmd -Static -Full    # Full: dist/Release-static-full/jietuba_pp.exe, embeds ONNX Runtime and ships the default PP-OCR models
```

The ARM64 build is cross-compiled on x64: build the x64 static Qt first, then run `.\scripts\build_qt.ps1 -Static -Arch arm64` and `.\build.cmd -Static -Arch arm64`. It needs Visual Studio's MSVC ARM64 build tools and `rustup target add aarch64-pc-windows-msvc`. The version number comes from the repository's `VERSION` file.

The PP-OCR models are in the repository's [models/](models/) directory: `PP-OCRv6_det_small.onnx` and `PP-OCRv6_rec_small.onnx`. Snipping Tool OCR uses files from the local Windows 11 Snipping Tool, copied to `%LOCALAPPDATA%\Jietuba\oneocr` on first use; nothing else needs to be downloaded.

### macOS

You need a Mac with Apple silicon, Xcode's command line tools, CMake, Ninja, PowerShell (`pwsh`), the Rust toolchain and the official Qt 6.12.1 for macOS (Homebrew's Qt cannot be packaged). From the repository root:

```bash
aqt install-qt mac desktop 6.12.1 clang_64 -m qtimageformats -O ~/Qt    # pip install aqtinstall
cpp/scripts/package_macos.sh --qt ~/Qt/6.12.1/macos                     # the .dmg goes to cpp/dist/macos
```

To build and run only the tests:

```bash
cmake -S cpp -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON -DCMAKE_PREFIX_PATH=$HOME/Qt/6.12.1/macos
cmake --build build
ctest --test-dir build --output-on-failure
```

---

<a id="development"></a>

## Development and Tests

`.\build.cmd` builds and runs all the tests. Tests whose names end in `_desktop` inject real keyboard and mouse input, register global hotkeys and capture the screen, so leave the mouse and keyboard alone while they run. To run only the tests that need no desktop:

```powershell
$env:PATH = "$PWD\.sdk\6.12.1\msvc2022_64\bin;$env:PATH"
ctest --test-dir build\msvc -C Release --output-on-failure -E "_desktop$|_windows_parity$"
```

The test programs run in a temporary sandbox and never read or write your own settings, clipboard history or logs. There are also analysis builds (`scripts\check.ps1`: AddressSanitizer, code analysis, leak detection) and coverage (`scripts\coverage.ps1`).

[C++ CI](.github/workflows/cpp.yml) builds every pull request, runs offscreen tests and checks line coverage. Desktop tests run separately and their failures do not block that check. When `rust_libs/` changes, [Rust CI](.github/workflows/rust.yml) runs Rust unit tests and rechecks third-party notices.

Windows and macOS share most of the code. When `cpp/` or `rust_libs/` changes, [macOS CI](.github/workflows/macos.yml) builds it on a Mac and runs the tests there, without blocking the pull request. On Windows, `python scripts\check_macos.py` finds most macOS compile errors in about a minute.

Releases are made by [build.yml](.github/workflows/build.yml): the tag must be `release-<version in the VERSION file>`. [lite.yml](.github/workflows/lite.yml) builds Lite and Full for x64 and ARM64; the release workflow signs them when configured and packages them as `jietuba_lite-<tag>-<arch>.zip` and `jietuba_pp-<tag>-<arch>.zip`. The macOS disk image comes from [macos_package.yml](.github/workflows/macos_package.yml), which is started by hand.

---

## Directory Structure

```text
# Project root
├── README.md / README_zh-CN.md / README_zh-TW.md / README_JA.md / README_KO.md   # English, Chinese, Japanese and Korean documentation
├── VERSION                  # Version number, read by CMake and the release workflow
├── app.ico                  # Application and updater icon
├── licenses/                # Third-party licenses shipped with the release packages
│
├── cpp/                     # C++ (Qt6) implementation
│   ├── src/                 # Source, organized as <package>/<module>; macOS code is in mac_* files
│   │   ├── annotation/      # Live screen annotation — one layer over every screen, pass-through, drawings move across screens
│   │   ├── app/             # Application — startup, capture window, settings window, tray menu, welcome wizard, updates
│   │   ├── barcode/         # QR code and barcode recognition (zxing-cpp)
│   │   ├── canvas/          # Canvas — editing core, undo, layers
│   │   ├── capture/         # Capture — screenshots, window and element detection
│   │   ├── clipboard/       # Clipboard manager — history, groups/quick launch, import/export, search
│   │   ├── core/            # Core — logging, resources, theme, i18n, hotkeys
│   │   ├── gif/             # GIF/MP4 recording, GIF editing, playback, export
│   │   ├── ocr/             # Snipping Tool OCR and PP-OCR
│   │   ├── pin/             # Pins — text, images, files, annotation, OCR and translation
│   │   ├── settings/        # Unified settings
│   │   ├── stitch/          # Long screenshot stitching
│   │   ├── text_recognition/ # OCR result layout
│   │   ├── tools/           # Drawing tools — pen, rectangle, arrow, text, mosaic and more, with the toolbar and settings panels
│   │   ├── translation/     # Multi-provider translation and read-aloud
│   │   ├── ui/              # UI components shared by every window
│   │   └── video/           # MP4 recording worker
│   ├── native/              # C interface to rust_libs, linked statically
│   ├── resources/           # Default settings, UI translations (XML), log messages
│   ├── scripts/             # Build, Qt SDK setup, translation compiling
│   └── tests/               # QtTest tests and reference data
│
├── rust_libs/               # Rust libraries, linked statically into the C++ build through cpp/native
│   ├── gifrecorder/         # GIF frame storage, playback and encoding
│   ├── longstitch/          # Long screenshot stitching algorithm
│   ├── pyclipboard/         # Low-level clipboard operations
│   ├── ppocr_rust/          # PP-OCR (PaddleOCR) + Pix2Text-MFR ONNX recognition engine
│   ├── hdrcapture/          # HDR desktop capture (Windows)
│   ├── updater/             # Standalone updater: replaces only the application EXE on Windows, checks for updates on macOS
│   └── video_recorder/      # Media Foundation recording and WASAPI system audio capture (Windows)
│
├── models/                  # PP-OCR ONNX models (shipped with the Full and macOS packages)
│   ├── PP-OCRv6_det_small.onnx   # Text detection model (DBNet)
│   └── PP-OCRv6_rec_small.onnx   # Text recognition model (CRNN/CTC)
│
└── svg/                     # SVG icons
```

## Module Details

Module-by-module details are in [docs/MODULES.md](docs/MODULES.md).

---

## License

Copyright and the MIT license are in [LICENSE](LICENSE); Qt and other third-party components are described in [THIRD-PARTY-NOTICES.md](cpp/THIRD-PARTY-NOTICES.md).
