# 独立 Rust 更新器

支持 Windows x64 / ARM64，按主程序通过 `--variant` 报告的版本类型选择 GitHub Release ZIP：`full` 取完整版包里的 `jietuba_pp.exe`，`lite` 取轻量版包里的 `jietuba_lite.exe`。只提取对应 EXE 并原地替换当前主程序，主程序改过文件名也照常更新；不修改配置、剪贴板历史、模型或其他文件。
版本类型由打包脚本写入程序内的 `updater/app_variant.txt`。缺少对应下载包时停止更新，不切换版本类型。
校验 ZIP 可读、根目录 EXE 唯一、PE 格式有效且匹配已安装应用的架构。

## 发布清单与下载源

每个发布带一个 `jietuba-update.json`，写明版本号、更新说明和各个包的大小、SHA-256，由发布流程（`scripts/sign_update.py`）用 Ed25519 私钥签名。更新器用编进程序的公钥（`release_keys.txt`）验签名，并核对版本号和包的内容；对不上就不装，不管是从哪里下载的。

平时只访问 GitHub。查版本、取清单、下载包各自连续失败 3 次才换 Gitee 上的社区镜像；检查时已经换到镜像的，下载从镜像开始，镜像不行再回 GitHub。一个包 15 分钟没下完、或下到的内容不对，不再重试，直接换。GitHub 能连上但慢，不算失败：10 秒连不上，或连上后 30 秒没有数据才算。镜像发布页只用来得知版本号，更新说明和发布时间取自清单。

公钥有两把：第一把的私钥在仓库的 `signing` 环境里（`UPDATE_SIGNING_KEY`），第二把只离线保存。第一把泄露时用第二把签名，已装的版本仍能更新到换了公钥的新版。

## macOS

不替换程序：`check` 只返回发布页信息（`asset_name` 为空、没有下载源），`download`、`apply`、`recover` 报 `platform`。
`download-model` 写入 `~/Library/Application Support/Jietuba/models/`。
CMake（`JIETUBA_UPDATES`）把它编成 `jietuba_cpp.app/Contents/Helpers/jietuba_updater`，主程序直接运行。

## 构建

```powershell
cargo rustc --locked --profile updater --target x86_64-pc-windows-msvc --manifest-path rust_libs/Cargo.toml -p jietuba-updater --bin jietuba_updater -- -C target-feature=+crt-static
```

以上命令在仓库根目录执行。ARM64 将目标改为 `aarch64-pc-windows-msvc`。
`build.rs` 用 Windows SDK 的 `rc.exe` 把根目录的 `app.ico`（与主程序同一图标）、版本信息和 manifest 嵌入 exe。
C++ 版的单文件构建（`cpp/CMakeLists.txt`）自动构建并内嵌更新器，不参与 maturin 或 PyPI 发布。
应用版本取自仓库根目录的 `VERSION` 文件，更新器 crate 版本独立维护。

依赖变化后使用 `cargo about generate --manifest-path rust_libs/updater/Cargo.toml -o rust_libs/updater/THIRD-PARTY-NOTICES.txt rust_libs/updater/notices.hbs` 更新第三方许可。

## 命令与协议

- `check --install-exe PATH --current-version VERSION --variant full|lite`：检查新版本。结果带 GitHub 的 `published_at`，应用据此推迟自动安装。
- `download --install-exe PATH --current-version VERSION --variant full|lite --release-file PATH`：按发布清单下载检查结果中的那个版本。
- `apply --install-exe PATH --current-version VERSION --variant full|lite --transaction ID --parent-pid PID [--failure-message TEXT]`：准备安装并等待应用授权退出。`--failure-message` 是交接后失败时原生提示的正文，由应用按界面语言传入。
- `recover --install-exe PATH --transaction ID`：关闭应用后恢复指定事务。

`--transaction ID` 为 32 位小写十六进制。缓存默认位于 `%LOCALAPPDATA%/jietuba/updater`，可通过 `--cache-dir PATH` 指定绝对路径。

出错时 `error` 事件的 `code` 是稳定的错误类别，应用据此显示界面语言的提示；`message` 为中文诊断信息，只写日志。

标准输出使用 JSONL：`{"protocol":1,"event":"progress","transaction":"...","data":{"received":0,"total":123,"source":"..."}}`。
标准输入接受 `{"protocol":1,"transaction":"...","command":"cancel"}` 或 `go`。
收到 `ready` 后才能发送 `go`；交接前断连视为取消。收到 `handed_off` 后应用正常退出，worker 独立等待已确认的应用及 onefile 父进程退出，最多 60 秒，不强杀。

`download_file` 支持候选源、重试、进度和取消，程序包和模型都用它；某个源的内容和期望的大小或 SHA-256 对不上就不再重试它，直接换下一个源。断线、取消或退出后从已下的部分接着下，换了源也一样；源不支持续传（如 Gitee）时重新接收整个文件。没下完的更新包以 `<sha256>.part` 留在缓存目录，模型留在 `models/.download-<id>/`，7 天没动由主程序启动时清理。连上后 30 秒收不到数据也算失败。
设置了 Windows 系统代理（固定地址或 PAC 脚本）时走代理，不支持 SOCKS；没有设置时沿用环境变量。

## 恢复与限制

安装目录的 `.jietuba-update/ID/` 保存备份、暂存 EXE 和 `journal.json`，保留最近一次备份。
系统无法启动新版时自动恢复并启动旧版；进程启动成功不代表业务初始化成功，启动后的故障可手动执行 `recover`，ID 取自事务文件夹名。主程序挪了位置或改了名也能恢复。
中途断电留下的记录不影响下次更新，完成后一并清理；同一文件夹里另一个主程序的记录不动。
文件占用、外部修改或备份损坏时停止恢复并保留记录。交接后的失败写入缓存 worker 目录的 `result.json`，并显示原生提示。
重启时清理旧 PyInstaller 环境，使新版重新解包。
