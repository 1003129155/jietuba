<div align="center">

<img src="svg/%E6%89%98%E7%9B%98.svg" width="128" alt="jietuba logo" />

# jietuba

**Windows・macOS 向けスクリーンショット・画面描画・OCR・ピン留め・翻訳・クリップボードツール**

[![build](https://img.shields.io/github/actions/workflow/status/1003129155/jietuba/cpp.yml?branch=master2&label=build&style=flat-square)](https://github.com/1003129155/jietuba/actions/workflows/cpp.yml) [![license](https://img.shields.io/github/license/1003129155/jietuba?style=flat-square)](LICENSE) [![release](https://img.shields.io/github/v/release/1003129155/jietuba?style=flat-square)](https://github.com/1003129155/jietuba/releases/latest) ![platform](https://img.shields.io/badge/Windows-x64%20%7C%20ARM64-0078D4?style=flat-square) ![platform](https://img.shields.io/badge/macOS%2015%2B-Apple%20silicon-000000?style=flat-square)

[Windows 版・macOS 版をダウンロード](https://github.com/1003129155/jietuba/releases/latest) · [ソースからビルド](#source-setup) · [開発とテスト](#development)

[簡体中文](README_zh-CN.md) | [繁體中文](README_zh-TW.md) | [English](README.md) | **日本語** | [한국어](README_KO.md)

</div>

## 概要

jietuba は Windows と macOS 向けの無料・オープンソースのスクリーンショット・作業支援ツールです。スクリーンショットへの注釈、画面描画、OCR、翻訳、何でもピン留め、録画、クリップボード履歴をひとつに統合。キャプチャ・ピン留め・クリップボードがつながり、撮ったものはいつでも見つけ出して再利用できます。

## スクリーンショット ⇄ ピン留め ⇄ クリップボード、滑らかにつながる

キャプチャを履歴に保存し、ワンクリックで画面にピン留め。注釈を加えたり文字を取り出したりして、再びクリップボードへ。3 つの機能が連携し、ひと続きの操作で完結します。

- **豊富なキャプチャツール、滑らかな操作感**：ウィンドウやコントロールに吸着し、十数種類の注釈ツールをすぐに使用。上下左右のスクロールキャプチャ、自動スクロール、複数モニター、異なる DPI に対応し、Windows では HDR キャプチャも使えます。
- **何でもピン留め**：テキストも画像もファイルも、必要なものをワンクリックで画面に固定して、見ながら作業。拡大縮小、注釈、文字の取り出し、翻訳もその場で。
- **クリップボードですべて記録**：自分で撮ったスクリーンショットだけでなく、どこからコピーしたものでも履歴に保存。グループやお気に入りで整理し、検索・絞り込み・複数項目のドラッグで、大切な情報をいつでも取り出せます。内容を使いたいウィンドウに直接ドラッグしたり、画面にピン留めしたりできます。
- **軽くて快適、少ないメモリ**：徹底した性能最適化で応答が速く、低スペック PC でも負荷の高い作業を滑らかにこなせます。Windows では実測の常駐メモリ（ワーキングセット）がアイドル時に約 3 MB まで下がり、負荷の高い使い方でもメモリ使用量を低く抑えています。インストールも不要で、展開してすぐ使えます。

C++（Qt6）で実装し、画像処理・クリップボード・PP-OCR エンジンなどのコアは Rust で実装しています。Windows x86_64 および ARM64 と、Apple シリコン搭載 Mac の macOS 15 以降に対応。以前の Python（PySide6）実装は [`archive/python`](https://github.com/1003129155/jietuba/tree/archive/python) ブランチにアーカイブ済みで、今後は更新しません。

## 機能一覧

<table>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="キャプチャと注釈" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/annotate.gif" />
<p><b>キャプチャと注釈</b><br>ウィンドウやコントロールを自動認識。ペン、矢印、番号、モザイク、スポットライト、透かしなど十数種の注釈をいつでも元に戻せます。</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="クリップボード履歴" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/clipboard.gif" />
<p><b>クリップボード履歴</b><br>すべて記録、何でもピン留め。グループ分け、お気に入り、検索、絞り込み、複数項目のドラッグで、コピーした情報がいつでも見つかります。</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="スクロールキャプチャ" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/scroll.gif" />
<p><b>スクロールキャプチャ</b><br>上下左右の 4 方向を自動結合し、自動スクロールにも対応。戻しても位置合わせだけで短くならず、余分な部分はワンクリックで切り取れます。</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="OCR 文字認識" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/ocr.gif" />
<p><b>OCR 文字認識</b><br>Windows と macOS の両方で PP-OCR を使え、Windows 11 では Snipping Tool の OCR も選べます。すべてオフライン認識。折り返しの結合や句読点も自動で整え、表は Excel に書き出せます。</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="ピン留め" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/pins.gif" />
<p><b>何でもピン留め</b><br>ワンクリックで画面に固定し、見ながら作業。拡大縮小、注釈、文字の取り出し、翻訳もその場で。</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="GIF と MP4 の録画" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/record.gif" />
<p><b>GIF / WebP / MP4 録画</b><br>録画中に注釈やカメラ映像を重ねられ、録画後は再生しながら編集でき、押したショートカットキーも表示可能。MP4 はフレームレートとビットレートを指定でき、システム音声・マイク・マウスポインターも録画。</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="翻訳" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/translate.gif" />
<p><b>翻訳</b><br>選択した文字をワンキーで翻訳。スクリーンショットも翻訳でき、訳文を原文の上にそのまま重ねて表示できます。DeepL、Google、Azure、Amazon、Baidu、Volcengine、Tencent Cloud、Youdao、DeepSeek、OpenAI 互換 API に対応し、結果の読み上げもできます。</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="画面に直接描画" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/draw.gif" />
<p><b>画面に直接描画</b><br>画面に直接書き込み、操作しながら説明。ホワイトボードとカーソルハイライトで、デモや授業をわかりやすく。</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="コラージュ" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/collage.gif" />
<p><b>コラージュ</b><br>複数の画像を 1 枚に。縦、横、自由配置から選べ、間隔や背景も調整できます。そのまま注釈を書き込み、コピー、保存、画面へのピン留めまで。</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="グローバルマウスショートカット" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/shortcuts.gif" />
<p><b>グローバルマウスショートカット</b><br>修飾キーを押したままドラッグして、すぐにキャプチャ・ピン留め・文字認識・翻訳・QRコード／バーコードの読み取り。</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="コード読み取り" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/scan.gif" />
<p><b>コード読み取り</b><br>選択範囲内の QR コードとバーコードを一度に複数読み取り、それぞれの位置を画像に示します。</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="数式認識" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/formula.gif" />
<p><b>数式認識</b><br>数式を囲むと、編集できる LaTeX に。数式モデルをダウンロードすれば、オフラインで認識します。</p>
</td>
</tr>
</table>

ほかにも：PDF エクスポート、透かし、遅延キャプチャ、6 つの表示言語（簡体字中国語、繁体字中国語、英語、日本語、韓国語、ロシア語）。


---

## ダウンロードと起動

### Windows

1. [Releases ページ](https://github.com/1003129155/jietuba/releases/latest)を開き、端末に合わせて `-x64.zip` または `-arm64.zip` で終わるファイルをダウンロードします。ランタイムのインストールは不要です。
2. ZIP 全体を展開し、中の exe をダブルクリックして起動します。

|  | 完全版 `jietuba_pp-…zip` | 軽量版 `jietuba_lite-…zip` |
|---|---|---|
| 中身 | `jietuba_pp.exe` と同じ階層の `models/` フォルダー（両方必要） | 単一の `jietuba_lite.exe` |
| OCR エンジン | Snipping Tool OCR + 同梱の PP-OCR。システムの Snipping Tool がなくても認識可能 | 既定では Windows 11 Snipping Tool OCR。必要に応じて設定から [PP-OCR コンポーネント](#ppocr-pack)をダウンロード |
| おすすめ | Windows 10、またはすぐに OCR を使いたい場合 | Windows 11 で、サイズを小さくしたい場合 |

どちらも利用可能なエンジンを自動選択し、Windows 11 Snipping Tool OCR を優先、それがなければ PP-OCR を試みます。設定の「OCR設定」で手動選択もできます。対応言語はエンジンとモデルによって異なり、同梱の PP-OCRv6 small は中国語・英語・日本語に対応します。Snipping Tool がない場合や、11.2308 より古く「テキスト アクション」がない場合、軽量版で文字を認識するには利用可能な Snipping Tool OCR または PP-OCR コンポーネントが必要です。

> [!NOTE]
> ブラウザーからダウンロードすると Windows の警告が表示される場合があります。表示されたら「詳細情報」をクリックし、「実行」を選択すると起動できます。

> [!WARNING]
> 2 つの版は設定とクリップボード履歴を共有するので切り替えて使えますが、同時に起動しないでください。既定のホットキーが競合します。

> [!TIP]
> 設定は既定で `%APPDATA%\Jietuba\settings.ini` に保存されます。exe の隣に `settings.ini`（空のファイルでも可）を置くとそちらを使うので、プログラムのフォルダーをコピーすれば設定も持ち運べます。スクリーンショットの保存先、クリップボード履歴の場所、自動起動など、このパソコンでしか意味のない項目は引き続きレジストリに残ります。クリップボード履歴は既定で `%APPDATA%\pyclipboard` にあり、設定の「クリップボード」ページで場所を変えられます。

### macOS

Apple シリコン搭載の Mac と macOS 15 以降が必要です。

1. [Releases ページ](https://github.com/1003129155/jietuba/releases/latest)から `jietuba-<バージョン>-macos-arm64.dmg` をダウンロードし、開いて jietuba を「アプリケーション」にドラッグします。
2. Apple の公証を受けていないため、最初に開くときは macOS にブロックされます。「システム設定 → プライバシーとセキュリティ」を開き、下にスクロールして「このまま開く」をクリックしてください。
3. 求められる 2 つの権限を許可します。「画面収録とシステムオーディオ録音」はスクリーンショットと録画に、「アクセシビリティ」はマウスショートカット、自動スクロール、キー表示、他のアプリへの貼り付けに使います。マイクとカメラは、録画で使うときにだけ確認されます。

PP-OCR と既定のモデルを同梱しているので、すぐに文字認識を使えます。Snipping Tool OCR、HDR キャプチャ、エクスプローラーの右クリックメニュー、管理者としての実行は Windows 版だけの機能です。

> [!TIP]
> 既定のホットキーは Control + Option（⌃⌥）と数字の 1～5 です。設定とクリップボード履歴は `~/Library/Application Support/Jietuba` にあり、クリップボード履歴の場所は設定の「クリップボード」ページで変えられます。

### 更新

Windows 版では、更新機能を含む最初のリリースをインストールした後、**バージョン情報 → 更新を確認 → 更新して再起動**で更新できます。対応する GitHub Release ZIP をダウンロードし、メイン EXE のみを置換して再起動します。設定、クリップボード履歴、モデルなどのファイルは保持されます。録画、書き出し、保存を終了してからインストールしてください。直前の EXE は `.jietuba-update/` に保存されます。[復元手順](rust_libs/updater/README.md)を参照してください。2.1.8 より前の Python 版はワンクリック更新で C++ 版に置き換わり、設定・クリップボード履歴・モデルはそのまま保持されます。

自動更新は既定でオンです。起動の約 1 分後に確認し、その後は 1 日 1 回確認します。新しいリリースは公開から 2 日たつとバックグラウンドでダウンロードされ、次回の起動時にインストールされます。ウェルカムウィザードまたは設定の**その他 → 更新**でオフにできます。手動の更新確認には 2 日の待ち時間はありません。

macOS 版も自動で確認しますが、新しいバージョンがあることを知らせるだけです。新しい `.dmg` をダウンロードし、「アプリケーション」の jietuba を置き換えてください。設定、クリップボード履歴、許可した権限はそのまま残ります。

### 数式認識（全パッケージ共通）

数式を 1 つ囲むと、Pix2Text-MFR がオフラインで認識し、編集できる LaTeX にします（約 39 MiB、「OCR モデルの管理」でダウンロード）。

<a id="ppocr-pack"></a>

### PP-OCR コンポーネント（Windows 軽量版）

軽量版には PP-OCR の前処理・後処理は含まれますが、ONNX Runtime とモデルは含まれません。設定の「OCR モデルの管理」から取得できます。モデルは ModelScope（失敗時は GitHub）から、ONNX Runtime は PyPI またはミラーで配布される Microsoft の `onnxruntime` wheel から取得し、内蔵カタログのサイズとハッシュで検証します。PP-OCRv6、PP-OCRv5、各種言語別のモデルを選ぶほか、ローカルの ONNX ファイルも追加できます。ダウンロード、追加、切り替えに再起動は不要です。

手動で exe と同じ階層の `models/` フォルダーに置くこともできます。`PP-OCRv6_det_small.onnx` と `PP-OCRv6_rec_small.onnx`（リポジトリの [models/](models/) にあります）、および ONNX Runtime 1.24 以上の CPU 専用 `onnxruntime.dll` です。

## コード署名ポリシー

Windows 版の `jietuba_pp.exe` と `jietuba_lite.exe` は、GitHub Actions が本リポジトリの [cpp/](cpp/) の C++ ソースからビルドします。リリース手順は SignPath によるコード署名に対応していますが、署名の有無はビルド設定によって異なります。各リリースの説明と EXE のデジタル署名をご確認ください。

macOS 版のディスクイメージも、GitHub Actions が同じソースからビルドします。本プロジェクト独自の証明書で署名しており、Apple の公証は受けていません。

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

- コミッター・レビュアー・承認者：[@1003129155](https://github.com/1003129155)
- 外部からの貢献は Pull Request で受け付け、メンテナーのレビュー後にのみマージします。

<a id="privacy"></a>

### プライバシー

キャプチャ、OCR、注釈、録画、クリップボード履歴はこの PC 上で処理・保存します。オフにできる自動更新を除き、通信するすべての機能はユーザーの手動操作が必要です。対象の機能は以下のとおりです。

- 通常のキャプチャ、OCR 認識、クリップボード記録に内容のアップロードは不要です。PP-OCR の認識にはローカルのモデルと ONNX Runtime が必要です。
- 翻訳対象のテキストは、設定で選んだサービスに設定済みの認証情報を使って送信され、そのサービスのプライバシーポリシーが適用されます。独自の OpenAI 互換エンドポイントをこの PC 上のサービスに設定した場合は、そのローカルエンドポイントに送信します。
- 自動更新がオンのとき（既定でオン。ウェルカムウィザードまたは設定の**その他 → 更新**でオフにできます）、1 日 1 回 GitHub に接続してリリース情報を取得し、Windows 版では公開から 2 日たったリリースのパッケージもダウンロードします。**バージョン情報 → 更新を確認**で手動で確認・インストールするときも GitHub に接続します。GitHub に続けて何度も接続できない場合は、Gitee 上のコミュニティミラーから取得します。パッケージはインストール前に必ず本プロジェクトの署名を検証します。
- 「OCR モデルの管理」でモデルや ONNX Runtime を取得する際は、ModelScope、GitHub、Hugging Face、hf-mirror.com、PyPI、内蔵カタログのミラーに接続します。コンポーネントのダウンロード用であり、認識対象の画像は送信しません。
- 翻訳設定で接続テストやモデル一覧の取得を行うと、設定したサービスのエンドポイントに接続します。接続テストは固定のサンプル文を送り、モデル一覧の取得ではクリップボードの内容を送りません。

---

<a id="source-setup"></a>

## ソースからビルド

### Windows

Visual Studio の「C++ によるデスクトップ開発」（CMake を含む）、Rust MSVC ツールチェーン、Qt 6.12 の MSVC SDK が必要です。`cpp/` で PowerShell から実行します。

```powershell
.\scripts\build_qt.ps1                              # Qt の公式ソースに scripts/qt_patches の修正を当てて .sdk/ に SDK をビルド
.\build.cmd                                         # ビルド・テストし dist/Release に配置
```

手持ちの Qt 6 MSVC x64 SDK を使う場合は `.\scripts\build.ps1 -QtRoot C:\Qt\6.12.1\msvc2022_64` を使います（scripts/qt_patches の修正は入りません）。`-SkipTests` でテストを省略、`-Configuration Debug` で Debug ビルドです（SDK は `build_qt.ps1 -WithDebug` でビルドしたものが必要です）。ビルド後は `run.cmd` で起動できます。

リリース用の単一ファイル版は Qt と MSVC ランタイムを静的リンクするため、この 2 つを別途インストールする必要はありません。OCR のモデルと ONNX Runtime は上記のコンポーネント説明をご参照ください。まず `.\scripts\build_qt.ps1 -Static` で静的 SDK をビルドし、続けて次を実行します。

```powershell
.\build.cmd -Static          # 軽量版：dist/Release-static/jietuba_lite.exe
.\build.cmd -Static -Full    # フル版：dist/Release-static-full/jietuba_pp.exe（ONNX Runtime を内蔵し、既定の PP-OCR モデルを同梱）
```

ARM64 版は x64 上でクロスコンパイルします。先に x64 の静的 Qt をビルドし、`.\scripts\build_qt.ps1 -Static -Arch arm64` と `.\build.cmd -Static -Arch arm64` を実行します。Visual Studio の MSVC ARM64 ビルドツールと `rustup target add aarch64-pc-windows-msvc` が必要です。バージョン番号はリポジトリ直下の `VERSION` ファイルから取得します。

PP-OCR モデルはリポジトリの [models/](models/) にあります（`PP-OCRv6_det_small.onnx` と `PP-OCRv6_rec_small.onnx`）。Snipping Tool OCR はローカルの Windows 11 Snipping Tool のファイルを使い、初回使用時に `%LOCALAPPDATA%\Jietuba\oneocr` へ自動コピーするため、追加のダウンロードは不要です。

### macOS

Apple シリコン搭載の Mac、Xcode のコマンドラインツール、CMake、Ninja、PowerShell（`pwsh`）、Rust ツールチェーン、macOS 用の公式 Qt 6.12.1 が必要です（Homebrew の Qt ではパッケージを作成できません）。リポジトリのルートで実行します。

```bash
aqt install-qt mac desktop 6.12.1 clang_64 -m qtimageformats -O ~/Qt    # 先に pip install aqtinstall
cpp/scripts/package_macos.sh --qt ~/Qt/6.12.1/macos                     # dmg は cpp/dist/macos に作成
```

ビルドしてテストだけを実行するには次のようにします。

```bash
cmake -S cpp -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON -DCMAKE_PREFIX_PATH=$HOME/Qt/6.12.1/macos
cmake --build build
ctest --test-dir build --output-on-failure
```

---

<a id="development"></a>

## 開発とテスト

`.\build.cmd` はビルドしてすべてのテストを実行します。名前が `_desktop` で終わるテストは実際のデスクトップでキーボードとマウスの入力を注入し、グローバルホットキーを登録し、画面をキャプチャするため、実行中はマウスとキーボードに触れないでください。デスクトップを必要としないテストだけを実行するには次のようにします。

```powershell
$env:PATH = "$PWD\.sdk\6.12.1\msvc2022_64\bin;$env:PATH"
ctest --test-dir build\msvc -C Release --output-on-failure -E "_desktop$|_windows_parity$"
```

テストプログラムは一時的なサンドボックスで動作し、お使いの設定、クリップボード履歴、ログを読み書きしません。ほかに分析ビルド（`scripts\check.ps1`：AddressSanitizer、コード分析、リーク検出）とカバレッジ（`scripts\coverage.ps1`）があります。

[C++ CI](.github/workflows/cpp.yml) はすべてのプルリクエストでビルドし、オフスクリーンテストと行カバレッジの確認を行います。デスクトップテストは別に実行し、その失敗はこのチェックをブロックしません。`rust_libs/` の変更時は [Rust CI](.github/workflows/rust.yml) が Rust の単体テストとサードパーティライセンスの再確認を行います。

Windows と macOS はコードの大部分を共有しています。`cpp/` や `rust_libs/` の変更時は [macOS CI](.github/workflows/macos.yml) が Mac 上でビルドとテストを行いますが、プルリクエストはブロックしません。Windows では `python scripts\check_macos.py` で、macOS でのコンパイルエラーの大半を約 1 分で見つけられます。

リリースは [build.yml](.github/workflows/build.yml) で行い、タグは `release-<VERSION ファイルのバージョン>` とします。[lite.yml](.github/workflows/lite.yml) が x64 と ARM64 の軽量版・完全版をビルドし、リリース処理が設定に応じて署名・パッケージ化して、`jietuba_lite-<tag>-<arch>.zip` と `jietuba_pp-<tag>-<arch>.zip` を作成します。macOS 版のディスクイメージは、手動で起動する [macos_package.yml](.github/workflows/macos_package.yml) がビルドします。

---

## ディレクトリ構造

```text
# プロジェクトルート
├── README.md / README_zh-CN.md / README_zh-TW.md / README_JA.md / README_KO.md   # 英語・簡体字・繁体字・日本語・韓国語のドキュメント
├── VERSION                  # バージョン番号（CMake とリリースワークフローが参照）
├── app.ico                  # アプリと更新機能のアイコン
├── licenses/                # 配布パッケージに同梱するサードパーティライセンス
│
├── cpp/                     # C++（Qt6）実装
│   ├── src/                 # ソース（<パッケージ>/<モジュール> 構成、macOS 専用のコードは mac_* ファイル）
│   │   ├── annotation/      # 画面注釈 — 全画面を覆う1枚のレイヤー、透過の切り替え、注釈は画面をまたいで移動可
│   │   ├── app/             # アプリ本体 — 起動、キャプチャ画面、設定画面、トレイメニュー、初回ウィザード、更新
│   │   ├── barcode/         # QR コード・バーコード認識（zxing-cpp）
│   │   ├── canvas/          # キャンバス — 編集の中核、元に戻す、レイヤー
│   │   ├── capture/         # キャプチャ — スクリーンショット、ウィンドウ・要素の検出
│   │   ├── clipboard/       # クリップボード管理 — 履歴、グループ/クイック起動、インポート/エクスポート、検索
│   │   ├── core/            # コア — ログ、リソース、テーマ、国際化、ホットキー
│   │   ├── gif/             # GIF/MP4 録画、GIF 編集、再生、書き出し
│   │   ├── ocr/             # Snipping Tool OCR と PP-OCR
│   │   ├── pin/             # ピン留め — 最前面表示、編集、OCR、翻訳
│   │   ├── settings/        # 設定の一元管理
│   │   ├── stitch/          # 長いスクリーンショットの結合
│   │   ├── text_recognition/ # OCR 結果のレイアウト
│   │   ├── tools/           # 描画ツール — ペン、矩形、矢印、テキスト、モザイクなど、ツールバーと設定パネル
│   │   ├── translation/     # 複数プロバイダーの翻訳と読み上げ
│   │   ├── ui/              # 各ウィンドウ共通の UI コンポーネント
│   │   └── video/           # MP4 録画子プロセス
│   ├── native/              # rust_libs の C インターフェース（静的リンク）
│   ├── resources/           # 既定設定、UI 翻訳（XML）、ログ文言
│   ├── scripts/             # ビルド、Qt SDK の準備、翻訳のコンパイル
│   └── tests/               # QtTest のテストと照合データ
│
├── rust_libs/               # Rust ライブラリ（cpp/native 経由で C++ に静的リンク）
│   ├── gifrecorder/         # GIF フレームの保存・再生・合成エンコード
│   ├── longstitch/          # 長いスクリーンショット結合アルゴリズム
│   ├── pyclipboard/         # クリップボード操作
│   ├── ppocr_rust/          # PP-OCR (PaddleOCR) + Pix2Text-MFR ONNX 認識エンジン
│   ├── hdrcapture/          # HDR デスクトップキャプチャ（Windows）
│   ├── updater/             # 独立した更新機能：Windows ではメイン EXE だけを置き換え、macOS では新しいバージョンを確認
│   └── video_recorder/      # Media Foundation 録画と WASAPI システム音声の取得（Windows）
│
├── models/                  # PP-OCR ONNX モデル（完全版と macOS 版に同梱）
│   ├── PP-OCRv6_det_small.onnx   # 文字検出モデル (DBNet)
│   └── PP-OCRv6_rec_small.onnx   # 文字認識モデル (CRNN/CTC)
│
└── svg/                     # SVG アイコン
```

## モジュール詳細

各モジュールの詳細は [docs/MODULES.md](docs/MODULES.md) をご覧ください。

---

## ライセンス

著作権と MIT ライセンスは [LICENSE](LICENSE) に、Qt などのサードパーティコンポーネントについては [THIRD-PARTY-NOTICES.md](cpp/THIRD-PARTY-NOTICES.md) に記載しています。
