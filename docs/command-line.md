# 命令行参数 / Command-line options

[中文](#中文) · [English](#english)

## 中文

2.2.5 起可以从命令行、脚本或快捷方式截图。下面的例子用轻量版的 `jietuba_lite.exe`，完整版换成 `jietuba_pp.exe`，macOS 版换成 `/Applications/jietuba.app/Contents/MacOS/jietuba`。

- 程序已在运行时，新进程把截图交给它，自己立刻退出（`--save` 除外）。
- 程序没在运行时，只截这一次：不注册热键、不显示托盘图标，截完、保存完自动退出。

### 截图

| 参数 | 作用 |
|---|---|
| `--capture` | 进入框选，选完显示截图工具栏，和按截图热键一样。 |
| `--capture=<动作>` | 框选后不显示工具栏，直接执行动作，见下表。 |
| `--full` | 截鼠标所在的整块屏幕，不显示截图界面。 |
| `--region x,y,宽,高` | 截指定区域，不显示截图界面。坐标是虚拟桌面的物理像素（macOS 上是点），主屏左上角为 `0,0`。 |
| `--delay <秒>` | 先倒计时再截，0 到 60 秒。 |
| `--save <文件夹>` | 这次截图总是保存到该文件夹，不改设置。带这个参数时总由新进程自己截，不交给运行中的程序。 |
| `--pin-clipboard` | 把剪贴板里的内容钉到屏幕上，不能和上面的截图参数一起用。 |

`--full` 和 `--region` 不能同时使用。两者不带动作时默认复制到剪贴板。

### 动作

| 动作 | 作用 |
|---|---|
| `copy` | 复制到剪贴板 |
| `pin` | 钉图 |
| `copy_pin` | 复制并钉图 |
| `quick_save` | 快速保存到设置里的保存文件夹 |
| `ocr` | 识别文字 |
| `translate` | 翻译 |
| `scan_code` | 识别二维码或条码 |
| `long_screenshot` | 从所选区域开始长截图 |
| `record` | 从所选区域开始录屏 |
| `edit` | 打开截图编辑，和 `--capture` 一样 |

### 例子

```powershell
# 框选后直接识别文字
jietuba_lite.exe --capture=ocr

# 截鼠标所在的屏幕，存到 D:\shots
jietuba_lite.exe --full --save D:\shots

# 3 秒后截主屏左上角 800×600 的区域并钉图
jietuba_lite.exe --region 0,0,800,600 --delay 3 --capture=pin
```

```bash
# macOS：截鼠标所在的屏幕，存到图片文件夹
/Applications/jietuba.app/Contents/MacOS/jietuba --full --save ~/Pictures
```

参数写错时不截图，进程以退出码 2 结束。

## English

From 2.2.5 on, screenshots can be taken from the command line, a script or a shortcut. The examples use `jietuba_lite.exe` from the lite package; the full package uses `jietuba_pp.exe`, and the macOS version `/Applications/jietuba.app/Contents/MacOS/jietuba`.

- If the program is already running, the new process hands the capture to it and exits at once (except with `--save`).
- If it is not running, it takes just this one capture: no hotkeys and no tray icon, and it exits once the capture is done and saved.

### Capture

| Option | Effect |
|---|---|
| `--capture` | Starts a region selection, then shows the capture toolbar, as the capture hotkey does. |
| `--capture=<action>` | Starts a region selection and runs the action instead of showing the toolbar; see the table below. |
| `--full` | Captures the whole screen under the mouse without showing the capture window. |
| `--region x,y,width,height` | Captures the given area without showing the capture window. Coordinates are physical pixels of the virtual desktop (points on macOS), with `0,0` at the primary screen's top-left corner. |
| `--delay <seconds>` | Counts down first, 0 to 60 seconds. |
| `--save <folder>` | Always saves this capture to that folder, without changing the settings. With it, the new process always takes the capture itself instead of handing it to the running program. |
| `--pin-clipboard` | Pins what is on the clipboard to the screen. It cannot be combined with the capture options above. |

`--full` and `--region` cannot be used together. Without an action, both copy to the clipboard.

### Actions

| Action | Effect |
|---|---|
| `copy` | Copy to the clipboard |
| `pin` | Pin to the screen |
| `copy_pin` | Copy and pin |
| `quick_save` | Quick-save to the save folder in the settings |
| `ocr` | Recognize text |
| `translate` | Translate |
| `scan_code` | Read a QR code or barcode |
| `long_screenshot` | Start a long screenshot from the selected area |
| `record` | Start recording the selected area |
| `edit` | Open the capture editor, same as `--capture` |

### Examples

```powershell
# Select a region and recognize its text
jietuba_lite.exe --capture=ocr

# Capture the screen under the mouse and save it to D:\shots
jietuba_lite.exe --full --save D:\shots

# After 3 seconds, pin an 800×600 area at the primary screen's top-left corner
jietuba_lite.exe --region 0,0,800,600 --delay 3 --capture=pin
```

```bash
# macOS: capture the screen under the mouse and save it to the Pictures folder
/Applications/jietuba.app/Contents/MacOS/jietuba --full --save ~/Pictures
```

When an option is invalid, nothing is captured and the process exits with code 2.
