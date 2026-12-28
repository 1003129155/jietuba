<div align="center">

<img src="svg/%E6%89%98%E7%9B%98.svg" width="128" alt="截圖吧 logo" />

# 截圖吧

**Windows 與 macOS 截圖、螢幕繪製、OCR、釘圖、翻譯與剪貼簿工具**

[![build](https://img.shields.io/github/actions/workflow/status/1003129155/jietuba/cpp.yml?branch=master2&label=build&style=flat-square)](https://github.com/1003129155/jietuba/actions/workflows/cpp.yml) [![license](https://img.shields.io/github/license/1003129155/jietuba?style=flat-square)](LICENSE) [![release](https://img.shields.io/github/v/release/1003129155/jietuba?style=flat-square)](https://github.com/1003129155/jietuba/releases/latest) ![platform](https://img.shields.io/badge/Windows-x64%20%7C%20ARM64-0078D4?style=flat-square) ![platform](https://img.shields.io/badge/macOS%2015%2B-Apple%20silicon-000000?style=flat-square)

[下載 Windows 版與 macOS 版](https://github.com/1003129155/jietuba/releases/latest) · [從原始碼建置](#source-setup) · [開發與測試](#development)

[简体中文](README_zh-CN.md) | **繁體中文** | [English](README.md) | [日本語](README_JA.md) | [한국어](README_KO.md)

</div>

## 專案簡介

截圖吧是一款免費開源的截圖與效率工具，支援 Windows 和 macOS，集截圖標註、螢幕繪製、OCR、翻譯、萬物釘圖、螢幕錄影與剪貼簿歷史於一體。打通截圖、釘圖與剪貼簿，截下來的內容隨時找回、隨手再利用。

## 截圖 ⇄ 釘圖 ⇄ 剪貼簿，三向互通

截完存入歷史，從歷史一鍵釘回螢幕；釘圖繼續標註、取字，再複製回剪貼簿，三者聯動，一氣呵成。

- **豐富截圖工具，絲滑操作**：智慧吸附視窗與控制項，十餘種標註工具隨手可用；四向長截圖、自動滾動、多螢幕與混合 DPI，Windows 上還支援 HDR 截圖。
- **萬物釘圖**：一鍵釘住你需要的內容，文字、圖片、檔案，邊看邊用；縮放、標註、取字、翻譯，隨手完成。
- **剪貼簿記錄一切**：不只是自己的截圖，任何來源複製即記錄，群組收藏、搜尋篩選、多選拖出，重要內容隨時找回；任何內容都可以直接拖曳到想要的視窗，或者釘在桌面。
- **流暢又省記憶體**：效能深度最佳化，回應迅速，低階電腦的複雜場景也能流暢執行；Windows 上實測閒置時常駐記憶體（工作集）可低至約 3 MB，高強度使用時記憶體占用同樣很低，而且免安裝，解壓即用。

由 C++（Qt6）實作，影像處理、剪貼簿、PP-OCR 引擎等核心由 Rust 實作，支援 Windows x86_64 與 ARM64，以及 Apple 晶片的 macOS 15 及以上。早期的 Python（PySide6）實作已封存到 [`archive/python`](https://github.com/1003129155/jietuba/tree/archive/python) 分支，不再更新。

## 功能一覽

<table>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="截圖與標註" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/annotate.gif" />
<p><b>截圖與標註</b><br>智慧辨識視窗和控制項，畫筆、箭頭、序號、馬賽克、聚光燈、浮水印等十餘種標註，隨時復原重做。</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="剪貼簿歷史" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/clipboard.gif" />
<p><b>剪貼簿歷史</b><br>記錄一切，萬物釘圖。群組收藏、搜尋篩選、多選拖出，複製過的內容隨時找回。</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="滾動長截圖" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/scroll.gif" />
<p><b>滾動長截圖</b><br>上下左右四個方向自動拼接，可自動滾動；往回滾只定位不截短，一鍵裁掉多餘部分。</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="OCR 文字辨識" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/ocr.gif" />
<p><b>OCR 文字辨識</b><br>Windows 和 macOS 都有 PP-OCR，Windows 11 還能用系統剪取工具的 OCR，全部離線辨識，自動合併換行、整理標點；表格可匯出 Excel。</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="釘圖" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/pins.gif" />
<p><b>萬物釘圖</b><br>一鍵釘在螢幕上，邊看邊用。縮放、標註、取字、翻譯，隨手完成。</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="GIF 與 MP4 錄製" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/record.gif" />
<p><b>GIF / WebP / MP4 錄製</b><br>錄製中可標註、可顯示攝影機，錄完可回放剪輯、可顯示按過的快速鍵；MP4 可調影格率與位元速率，可錄系統聲音、麥克風和滑鼠游標。</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="翻譯" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/translate.gif" />
<p><b>翻譯</b><br>選中文字，一鍵翻譯；截圖也能翻譯，譯文可直接蓋在原文上。支援 DeepL、Google、Azure、Amazon、百度、火山引擎、騰訊雲、有道、DeepSeek 與 OpenAI 相容介面，結果可朗讀。</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="螢幕繪製" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/draw.gif" />
<p><b>螢幕繪製</b><br>直接在螢幕上書寫、標註，邊操作邊講解；白板和游標高亮，讓簡報、教學更直觀。</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="拼圖" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/collage.gif" />
<p><b>拼圖</b><br>多張圖拼成一張：直向、橫向或自由擺放，間距和背景隨手調，還能直接標註；拼好後複製、儲存或釘在螢幕上。</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="全域滑鼠快速鍵" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/shortcuts.gif" />
<p><b>全域滑鼠快速鍵</b><br>按住輔助按鍵拖曳，直接截圖、釘圖、辨識文字、翻譯或掃碼（QR Code / 條碼）。</p>
</td>
</tr>
<tr>
<td width="50%" valign="top">
<img width="100%" alt="掃碼" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/scan.gif" />
<p><b>掃碼</b><br>辨識選區裡的 QR Code 和條碼，一次多個，每個碼都在圖上標出來。</p>
</td>
<td width="50%" valign="top">
<img width="100%" alt="公式辨識" src="https://raw.githubusercontent.com/1003129155/jietuba/readme-media/formula.gif" />
<p><b>公式辨識</b><br>框選公式，得到可編輯的 LaTeX；下載公式模型後離線辨識。</p>
</td>
</tr>
</table>

還有：PDF 匯出、截圖浮水印、延遲截圖、六種介面語言（簡中、繁中、英、日、韓、俄）。

---

## 下載與使用

### Windows

1. 開啟 [Releases 下載頁](https://github.com/1003129155/jietuba/releases/latest)，依裝置下載以 `-x64.zip` 或 `-arm64.zip` 結尾的程式套件，無需安裝執行環境。
2. 完整解壓縮後按兩下其中的 exe 啟動。

|  | 完整版 `jietuba_pp-…zip` | 輕量版 `jietuba_lite-…zip` |
|---|---|---|
| 套件內容 | `jietuba_pp.exe` 和同層的 `models/` 目錄（都要保留） | 單一 `jietuba_lite.exe` |
| OCR 引擎 | 剪取工具 OCR + 內建 PP-OCR，不裝系統剪取工具也能辨識 | 預設使用 Windows 11 剪取工具的 OCR，可在設定裡下載 [PP-OCR 元件包](#ppocr-pack) |
| 適合 | Windows 10，或想要 OCR 開箱即用 | Windows 11，想要體積小 |

兩個版本預設自動選擇可用引擎：優先使用 Windows 11 剪取工具 OCR，否則嘗試 PP-OCR；可在設定的「OCR 設定」中手動切換。辨識語種取決於引擎和模型，完整版內建的 PP-OCRv6 small 支援中、英、日。剪取工具版本低於 11.2308（沒有「文字操作」）或未安裝剪取工具時，輕量版需要可用的剪取工具 OCR 或 PP-OCR 元件包才能辨識文字。

> [!NOTE]
> 透過瀏覽器下載後，Windows 可能顯示執行警告。出現提示時，按「更多資訊」，再選擇「仍要執行」即可啟動。

> [!WARNING]
> 兩個版本共用設定和剪貼簿歷史，可以互相換用，但不要同時執行，預設快速鍵會衝突。

> [!TIP]
> 設定預設保存在 `%APPDATA%\Jietuba\settings.ini`。在 exe 旁放一個 `settings.ini`（空檔案也可以），程式就改用它，複製程式資料夾即可帶走設定。截圖儲存資料夾、剪貼簿歷史位置、開機自動啟動這類只對本機有意義的項目仍留在登錄檔；剪貼簿歷史預設在 `%APPDATA%\pyclipboard`，可在設定的「剪貼簿」頁更換位置。

### macOS

需要 Apple 晶片的 Mac，系統為 macOS 15 或以上。

1. 開啟 [Releases 下載頁](https://github.com/1003129155/jietuba/releases/latest)，下載 `jietuba-<版本>-macos-arm64.dmg`，打開後把 jietuba 拖進「應用程式」。
2. 安裝檔沒有經過 Apple 公證，第一次打開會被系統擋下。到「系統設定 → 隱私權與安全性」，向下捲動，按「強制打開」即可。
3. 依提示開啟兩項權限：「螢幕與系統錄音」用於截圖和螢幕錄影；「輔助使用」用於滑鼠快速鍵、自動滾動、顯示按鍵和貼到其他程式。麥克風和相機只在錄影時選用它們才會詢問。

安裝檔內建 PP-OCR 和預設模型，裝好就能辨識文字。剪取工具 OCR、HDR 截圖、檔案總管右鍵選單和以系統管理員身分執行只有 Windows 版有。

> [!TIP]
> 預設快速鍵是 Control + Option（⌃⌥）加數字 1 到 5。設定和剪貼簿歷史都在 `~/Library/Application Support/Jietuba`，剪貼簿歷史可在設定的「剪貼簿」頁更換位置。

### 更新

Windows 版首次安裝包含更新器的版本後，可在**關於 → 檢查更新 → 一鍵更新並重新啟動**中升級。更新器下載符合架構的 GitHub Release ZIP，僅替換主 EXE 後重新啟動；保留設定、剪貼簿歷史、模型和其他檔案。錄製、匯出或背景儲存未結束時保留下載結果，結束工作後重試。最近一次主程式備份保存在 `.jietuba-update/` 中，詳見[更新器復原說明](rust_libs/updater/README.md)。2.1.8 之前的 Python 版一鍵更新後會換成 C++ 實作，設定、剪貼簿歷史和模型照常保留。

自動更新預設開啟：程式啟動約 1 分鐘後檢查一次，之後每天一次；新版本發行滿兩天後在背景下載，下次啟動程式時安裝。可在歡迎精靈或設定的**其他 → 更新**中關閉。手動檢查更新不受兩天的限制。

macOS 版同樣會自動檢查，但只提示有新版本：下載新的 `.dmg`，取代「應用程式」裡的 jietuba 即可，設定、剪貼簿歷史和已經給的權限都會保留。

### 公式辨識（各版本皆支援）

框選單一公式即可得到可編輯的 LaTeX，由 Pix2Text-MFR 離線辨識（約 39 MiB，於「管理 OCR 模型」中下載）。

<a id="ppocr-pack"></a>

### PP-OCR 元件包（Windows 輕量版）

輕量版帶 PP-OCR 的前後處理，但不帶 ONNX Runtime 和模型。可在設定的「管理 OCR 模型」中下載：模型從 ModelScope 取得，失敗時改用 GitHub，ONNX Runtime 從微軟發行的 `onnxruntime` wheel 中提取，下載來源包括 PyPI 和鏡像站；下載後依內建清單驗證檔案大小與雜湊。支援 PP-OCRv6、PP-OCRv5 和多種語種辨識模型，也可以新增本地 ONNX 檔案。下載、新增、切換都不用重新啟動。

也可以手動放進 exe 旁的 `models/` 目錄：`PP-OCRv6_det_small.onnx`、`PP-OCRv6_rec_small.onnx`（存放庫的 [models/](models/) 裡就有）和 ONNX Runtime 1.24 及以上的純 CPU 版 `onnxruntime.dll`。

## 程式碼簽章政策

Windows 發行套件中的 `jietuba_pp.exe` 和 `jietuba_lite.exe` 均由 GitHub Actions 從本存放庫 [cpp/](cpp/) 的 C++ 原始碼建置。發行流程支援透過 SignPath 進行程式碼簽章；是否簽章取決於該次建置組態，請以具體發行套件的 EXE 數位簽章和發行說明為準。

macOS 安裝檔由 GitHub Actions 從同一份原始碼建置，用本專案自己的憑證簽章，沒有經過 Apple 公證。

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

- 提交者、審查者、核准者：[@1003129155](https://github.com/1003129155)
- 外部貢獻透過 Pull Request 提交，經維護者審核後才會合併。

<a id="privacy"></a>

### 隱私說明

截圖、OCR、標註、螢幕錄影和剪貼簿歷史在本機處理和保存。除可以關閉的自動更新外，所有連線功能均需你手動觸發。具體包括：

- 日常截圖、OCR 辨識和剪貼簿記錄不需要上傳內容；使用 PP-OCR 前需準備好本地模型和執行階段程式庫。
- 翻譯時，待翻譯文字會傳送到設定中選定的服務，並使用你設定的憑證；該服務的隱私權政策適用。自訂 OpenAI 相容介面也可以指向本機服務，此時文字傳送到該本地端點。
- 自動更新開啟時（預設開啟，可在歡迎精靈或設定的**其他 → 更新**中關閉），程式每天存取一次 GitHub 取得版本資訊，Windows 版還會在新版本發行滿兩天後下載發行套件；在**關於 → 檢查更新**中手動檢查或安裝時也會存取 GitHub。連續多次連不上 GitHub 時，改從 Gitee 上的社群鏡像取得；發行套件安裝前都要核對本專案的簽章。
- 在「管理 OCR 模型」中下載模型或執行階段程式庫時，會存取 ModelScope、GitHub、Hugging Face、hf-mirror.com、PyPI 或內建清單中的鏡像來源；這些請求用於下載元件，不上傳待辨識圖片。
- 在翻譯設定中測試連線或取得模型清單時，會請求你設定的服務端點。連線測試傳送固定範例文字；取得模型清單不傳送剪貼簿內容。

---

<a id="source-setup"></a>

## 從原始碼建置

### Windows

需要 Visual Studio 的「使用 C++ 的桌面開發」（含 CMake）、Rust MSVC 工具鏈和 Qt 6.12 的 MSVC SDK。在 `cpp/` 目錄下用 PowerShell 執行：

```powershell
.\scripts\build_qt.ps1                              # 從 Qt 官方原始碼加上 scripts/qt_patches 的修改建置 SDK，放到 .sdk/
.\build.cmd                                         # 編譯、測試並部署到 dist/Release
```

使用自己的 Qt6 MSVC x64 SDK 時，用 `.\scripts\build.ps1 -QtRoot C:\Qt\6.12.1\msvc2022_64`（不含 scripts/qt_patches 的修改）；`-SkipTests` 跳過測試，`-Configuration Debug` 建置 Debug 版（SDK 需以 `build_qt.ps1 -WithDebug` 建置），建置完執行 `run.cmd` 即可。

發行用的單一檔案版靜態連結 Qt 和 MSVC 執行階段程式庫，無需另行安裝這兩項；OCR 所需模型與 ONNX Runtime 見上方元件包說明。先用 `.\scripts\build_qt.ps1 -Static` 建置一份靜態 SDK，再建置：

```powershell
.\build.cmd -Static          # 輕量版：dist/Release-static/jietuba_lite.exe
.\build.cmd -Static -Full    # 完整版：dist/Release-static-full/jietuba_pp.exe，內嵌 ONNX Runtime，附預設 PP-OCR 模型
```

ARM64 版在 x64 上交叉編譯：先建置好 x64 靜態 Qt，再執行 `.\scripts\build_qt.ps1 -Static -Arch arm64` 和 `.\build.cmd -Static -Arch arm64`，需要 Visual Studio 的 MSVC ARM64 建置工具和 `rustup target add aarch64-pc-windows-msvc`。版本號取自存放庫根目錄的 `VERSION` 檔案。

PP-OCR 模型放在存放庫的 [models/](models/) 目錄中，包括 `PP-OCRv6_det_small.onnx` 和 `PP-OCRv6_rec_small.onnx`。剪取工具 OCR 所需檔案取自本機的 Windows 11 剪取工具，首次使用時自動複製到 `%LOCALAPPDATA%\Jietuba\oneocr`，不需要另外下載。

### macOS

需要 Apple 晶片的 Mac、Xcode 命令列工具、CMake、Ninja、PowerShell（`pwsh`）、Rust 工具鏈和官方的 macOS 版 Qt 6.12.1（Homebrew 的 Qt 不能用來封裝）。在存放庫根目錄執行：

```bash
aqt install-qt mac desktop 6.12.1 clang_64 -m qtimageformats -O ~/Qt    # 先 pip install aqtinstall
cpp/scripts/package_macos.sh --qt ~/Qt/6.12.1/macos                     # dmg 在 cpp/dist/macos
```

只編譯並執行測試：

```bash
cmake -S cpp -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON -DCMAKE_PREFIX_PATH=$HOME/Qt/6.12.1/macos
cmake --build build
ctest --test-dir build --output-on-failure
```

---

<a id="development"></a>

## 開發與測試

`.\build.cmd` 會編譯並執行全部測試，其中名稱以 `_desktop` 結尾的測試會在真實桌面上注入鍵鼠、註冊全域快速鍵、截圖，執行期間不要操作滑鼠和鍵盤。只執行不需要桌面的測試：

```powershell
$env:PATH = "$PWD\.sdk\6.12.1\msvc2022_64\bin;$env:PATH"
ctest --test-dir build\msvc -C Release --output-on-failure -E "_desktop$|_windows_parity$"
```

測試程式都在臨時沙盒裡執行，不會讀寫本機的設定、剪貼簿歷史和日誌。另有分析建置（`scripts\check.ps1`：AddressSanitizer、程式碼分析、洩漏偵測）和涵蓋率（`scripts\coverage.ps1`）。

[C++ CI](.github/workflows/cpp.yml) 在每個 PR 上編譯、執行離屏測試並檢查行涵蓋率；桌面測試另行執行，其失敗不阻斷該檢查。改到 `rust_libs/` 時，[Rust CI](.github/workflows/rust.yml) 執行 Rust 單元測試並複查第三方授權。

Windows 和 macOS 共用大部分程式碼。改到 `cpp/` 或 `rust_libs/` 時，[macOS CI](.github/workflows/macos.yml) 會在 Mac 上編譯並執行測試，不阻斷 PR；在 Windows 上用 `python scripts\check_macos.py`，約一分鐘就能查出大部分 macOS 編譯錯誤。

發行由 [build.yml](.github/workflows/build.yml) 完成：標籤必須是 `release-<VERSION 檔案裡的版本>`；[lite.yml](.github/workflows/lite.yml) 建置輕量版和完整版（x64 與 ARM64），再由發行流程按組態簽章、封裝，分別產生 `jietuba_lite-<tag>-<arch>.zip` 和 `jietuba_pp-<tag>-<arch>.zip`。macOS 安裝檔由手動觸發的 [macos_package.yml](.github/workflows/macos_package.yml) 建置。

---

## 目錄結構總覽

```text
# 專案根目錄
├── README.md / README_zh-CN.md / README_zh-TW.md / README_JA.md / README_KO.md   # 英文、簡中、繁中、日文、韓文說明文件
├── VERSION                  # 版本號，CMake 與發行流程都讀它
├── app.ico                  # 程式與更新器圖示
├── licenses/                # 發行套件附帶的第三方授權
│
├── cpp/                     # C++（Qt6）實作
│   ├── src/                 # 原始碼，按 <套件>/<模組> 組織，macOS 專用程式碼在 mac_* 檔案裡
│   │   ├── annotation/      # 螢幕即時標註 — 一層蓋住所有螢幕、穿透切換、標註可跨螢幕拖動
│   │   ├── app/             # 應用層 — 啟動引導、截圖視窗、設定視窗、系統匣選單、歡迎精靈、更新
│   │   ├── barcode/         # QR Code/條碼辨識（zxing-cpp）
│   │   ├── canvas/          # 畫布 — 圖形編輯核心、復原、圖層
│   │   ├── capture/         # 截圖擷取 — 螢幕截圖、視窗與元素辨識
│   │   ├── clipboard/       # 剪貼簿管理 — 歷史、群組/快速啟動、匯入匯出、搜尋
│   │   ├── core/            # 核心 — 日誌、資源、主題、國際化、快速鍵
│   │   ├── gif/             # GIF/MP4 錄製、GIF 編輯、回放、匯出
│   │   ├── ocr/             # 剪取工具 OCR 與 PP-OCR
│   │   ├── pin/             # 釘圖 — 置頂、編輯、OCR、翻譯
│   │   ├── settings/        # 統一設定管理
│   │   ├── stitch/          # 長截圖拼接
│   │   ├── text_recognition/ # OCR 結果排版
│   │   ├── tools/           # 繪圖工具 — 筆、矩形、箭頭、文字、馬賽克等，以及工具列和設定面板
│   │   ├── translation/     # 多提供商翻譯與朗讀
│   │   ├── ui/              # 各視窗共用的介面元件
│   │   └── video/           # MP4 錄製子處理程序
│   ├── native/              # rust_libs 的 C 介面，靜態連結
│   ├── resources/           # 預設設定、介面翻譯（XML）、日誌文案
│   ├── scripts/             # 建置、Qt SDK 準備、翻譯編譯
│   └── tests/               # QtTest 測試與對照資料
│
├── rust_libs/               # Rust 程式庫原始碼，由 C++ 透過 cpp/native 靜態連結
│   ├── gifrecorder/         # GIF 影格儲存、回放與合成編碼
│   ├── longstitch/          # 長截圖拼接演算法
│   ├── pyclipboard/         # 剪貼簿底層操作
│   ├── ppocr_rust/          # PP-OCR (PaddleOCR) + Pix2Text-MFR ONNX 辨識引擎
│   ├── hdrcapture/          # HDR 桌面截圖（Windows）
│   ├── updater/             # 獨立更新器：Windows 上只替換主 EXE，macOS 上檢查新版本
│   └── video_recorder/      # Media Foundation 錄製與 WASAPI 系統聲音採集（Windows）
│
├── models/                  # PP-OCR ONNX 模型（隨完整版和 macOS 版發行）
│   ├── PP-OCRv6_det_small.onnx   # 文字偵測模型 (DBNet)
│   └── PP-OCRv6_rec_small.onnx   # 文字辨識模型 (CRNN/CTC)
│
└── svg/                     # SVG 圖示資源
```

## 模組詳細說明

各模組的詳細說明見 [docs/MODULES.md](docs/MODULES.md)。

---

## 授權

版權和 MIT 授權見 [LICENSE](LICENSE)；Qt 與其他第三方元件的說明見 [THIRD-PARTY-NOTICES.md](cpp/THIRD-PARTY-NOTICES.md)。
