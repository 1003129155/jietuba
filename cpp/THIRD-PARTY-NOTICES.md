# Third-party components

This is the C++ lite build of Jietuba, Copyright (c) 2025 JYAARU, under the MIT license in LICENSE.

The optional [Pix2Text-MFR INT8 + KV](https://huggingface.co/allahurodrigues/pix2text-mfr-int8-kv/tree/5898078734e94d1a83047245e43fe9c8d66ae202) community conversion is downloaded separately, from unchanged copies on [ModelScope](https://www.modelscope.cn/models/a10031/pix2text-mfr-int8-kv) and in [jietuba-models](https://github.com/1003129155/jietuba-models/releases/tag/pix2text-mfr-int8-kv), or from the original. Its MIT license (Breezedeus, Microsoft Corporation) is installed with the model in `models/pix2text-mfr-int8-kv/LICENSE`.

The build script copies these license texts into licenses/ beside the executable:

- The Snipping Tool OCR binding (`src/ocr/snipping_tool_ocr.cpp`) follows the oneocr package's interface to the Windows Snipping Tool engine, and the engine's model key is taken at build time from that package's `oneocr.py` (https://github.com/AuroraWright/oneocr, 1.0.12): MIT, `oneocr-LICENSE.txt`. The engine files belong to Microsoft; they are copied from the user's own Snipping Tool installation at run time and are not redistributed.
- zxing-cpp 3.1.1, linked statically: Apache-2.0, `zxing-cpp-LICENSE.txt`. Its bundled libzueci: BSD-3-Clause, with an MIT-licensed UTF-8 decoder, `libzueci-LICENSE.txt`.
- The Rust libraries of the repository's `rust_libs/`, linked statically through `native/`: the notices of each library's dependencies in `<library>-THIRD-PARTY-NOTICES.txt`. The updater is listed only in builds made with `-Updates`. `ppocr_rust` loads ONNX Runtime at run time through libloading 0.9.0: ISC, `libloading-LICENSE.txt`. ONNX Runtime itself is not part of the executable; the PP-OCR pack that brings its `onnxruntime.dll` carries its notices. hdrcapture contains code from windows-capture: MIT, `windows-capture-LICENSE.txt`. smart_erase is derived from the Smart Erase solver of Snow Draw Engine (https://github.com/mg-chao/snow-apps, `snow-draw-engine-gpui`), Copyright (C) 2026 mg-chao: Apache-2.0, `snow-draw-engine-LICENSE.txt`; its changes are listed in `rust_libs/smart_erase/NOTICE`.
- Lucide and Tabler icons among the SVG resources: `lucide-LICENSE.txt`, `tabler-icons-LICENSE.txt`.
- The emoji names and keywords in `svg/emoji_names/` are taken from the Unicode CLDR 49 annotations by `scripts/generate_emoji_names.py`: Unicode-3.0, `unicode-LICENSE.txt`.
- Qt and the third-party code inside it: `qt-THIRD-PARTY-NOTICES.txt`, with the license texts it names under `qt/`.

The default build ships Qt 6.12.1 (Core, Gui, Widgets, Svg, the qtimageformats plugins and the other plugins windeployqt selects) as DLLs; the single-file build (`-Static`) links the same modules statically. Qt is used under the LGPL-3.0-only option of its licensing. `scripts/qt_notices.ps1` writes `qt-THIRD-PARTY-NOTICES.txt` from the Qt SDK's SBOM for the Qt files each build actually ships: the libraries the executable links and the Qt DLLs deployed beside it, with every third-party component they contain (image codecs, font rendering, PCRE2, zlib and others) and its copyright lines. A license it names that has no text in licenses/qt stops the build; copy the text from the Qt sources' LICENSES folder.

Qt source: https://code.qt.io/cgit/qt/qtbase.git/tree/?h=v6.12.1

The shipped Qt is built from that source with the changes in `scripts/qt_patches` applied (font fallback on Windows); those patch files are the source of the modifications.

Qt licensing information: https://www.qt.io/licensing/open-source-lgpl-obligations

Qt Core uses the ICU that ships with Windows (`icuuc.dll` in System32); the build does not redistribute it.

Microsoft Visual C++ runtime DLLs, copied beside the executable in the default build, are supplied by the Microsoft toolchain and retain their applicable Microsoft redistribution terms; the single-file build links the runtime statically.

aqtinstall is a development-only downloader, not part of the runtime application.

## macOS

`scripts/package_macos.sh` puts these notices, `LICENSE` and `licenses/` into `jietuba.app/Contents/Resources/`. The differences from the Windows builds described above:

- Qt is the official Qt 6.12.1 build for macOS, unmodified, thinned to arm64 and shipped as separate frameworks and plugins in `Contents/Frameworks/` and `Contents/PlugIns/`. They can be replaced with a compatible build of one's own, after which the application has to be signed again (`codesign --force --deep -s - jietuba.app`). `licenses/qt-THIRD-PARTY-NOTICES.txt` is generated for the files in the package.
- ONNX Runtime 1.24.4, from Microsoft's onnxruntime wheel on PyPI, is `Contents/Frameworks/libonnxruntime.dylib`: MIT, `onnxruntime-LICENSE.txt` and `onnxruntime-ThirdPartyNotices.txt`.
- hdrcapture, video_recorder, windows-capture and the Visual C++ runtime are Windows only and are not part of it.
- The Rust crates linked into the program and into the updater helper are listed in `rust-THIRD-PARTY-NOTICES.txt` and `updater-THIRD-PARTY-NOTICES.txt`.

