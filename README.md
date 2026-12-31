# Co-op Tools

Co-op Tools 是面向 Windows x64 的桌面工具集。托盘宿主管理全局快捷键和工具生命周期，默认在后台预热并复用界面进程。搜索、截图、贴图、录屏、离线识字、剪贴板、窗口管理和开发辅助工具共用 32 个命令入口。

**v0.1.0 · 源码版**。从 [开发环境](#开发环境) 开始构建。仓库包含应用、测试、资源、依赖锁文件和许可材料。OCR 增强模型可单独下载。

## 使用便携目录

将完整程序目录解压到当前用户可写的位置。确认主程序旁存在 `portable.flag`，再运行 `CoopTools.exe`。便携数据保存在同级 `data\` 下。缺少标记时，默认使用当前用户的应用数据目录。关闭设置窗口会返回托盘。要结束后台进程，请从托盘退出。

| 操作 | 默认快捷键 |
|---|---|
| 打开搜索 | Alt + Space |
| 截图 | F1 |
| 贴图 | F3 |
| 剪贴板 | Alt + V |
| 识字工作台 | Alt + X |
| 纯净粘贴 | Ctrl + Shift + V |
| 取色 | Win + Shift + C，冲突时尝试 Ctrl + Alt + Shift + C |
| 在设置窗口查找命令 | Ctrl + K |

普通用户首次搜索时，后台枚举可访问的固定磁盘文件。冷启动期间结果会陆续补齐。额外权限仅用于 NTFS MFT/USN 快速路径。便携模式下 data/file_index.bin 包含本机的文件名和目录信息，请勿随安装包分享。命令行搜索和 MCP 默认受外部访问策略限制。启用前请限定允许的目录。使用 `coop-tools-cli.exe --help` 查看命令。通过 `coop-tools-cli.exe mcp` 启动只读 MCP 服务（标准输入输出通信，暴露 `search_files`、`search_content`、`get_index_status`，需启用 `search.externalApiEnabled` 并配置 `allowed_roots`）。

## 开发环境

准备 Windows x64、VS 2022 C++ Build Tools（含 Windows SDK、CMake 3.24+ 和 Ninja）、Git、Python 3.11+（含 `py` 启动器）和 rustup。首次获取依赖需要网络。建议使用较短的仓库路径。

首次在干净的仓库根目录打开 PowerShell。先在项目的 `.build` 目录准备固定版本的 vcpkg，构建脚本会优先复用这个检出目录。保留 Git 历史以便读取依赖基线。已有该目录时可跳过这组命令。

```powershell
git clone --no-checkout https://github.com/microsoft/vcpkg.git .build\vcpkg
if ($LASTEXITCODE) { throw 'vcpkg clone failed' }
git -C .build\vcpkg checkout --detach 9818f30a97c7d9a6e00fc86708cd065773d16ec8
if ($LASTEXITCODE) { throw 'vcpkg checkout failed' }
& .\.build\vcpkg\bootstrap-vcpkg.bat -disableMetrics
if ($LASTEXITCODE) { throw 'vcpkg bootstrap failed' }
```

在同一窗口配置编译临时目录、Rust 工具链和缓存：

```powershell
$root = (Get-Location).Path
$env:TEMP = "$root\.build\tmp"
$env:TMP = $env:TEMP
$env:RUSTUP_HOME = "$root\.build\rustup"
$env:CARGO_HOME = "$root\.build\cargo"
$env:CARGO_TARGET_DIR = "$root\.cargo_target"
$env:CARGO_BUILD_JOBS = "1"
New-Item -ItemType Directory -Path "$env:TEMP" -Force | Out-Null
rustup toolchain install "1.100.1-x86_64-pc-windows-msvc" --profile minimal --no-self-update
. ".\scripts\env_msvc.ps1"
& ".\scripts\build_static_deps.ps1" -PlanOnly
```

检查计划后，首次构建执行以下命令。路径含空格时，依赖构建脚本使用临时盘符处理部分上游配置脚本的路径限制。

```powershell
& ".\scripts\build_static_deps.ps1"
cargo fetch --locked --manifest-path "ui_host\gpui_shell\Cargo.toml" --target "x86_64-pc-windows-msvc"
$cacheDir = (Get-ChildItem "$env:CARGO_HOME\registry\cache" -Directory | Select-Object -First 1).FullName
$crateArchive = Join-Path $cacheDir "gpui-pre-windows-0.3.16.crate"
if (!(Test-Path -LiteralPath $crateArchive)) {
    Invoke-WebRequest -Uri "https://static.crates.io/crates/gpui-pre-windows/gpui-pre-windows-0.3.16.crate" -OutFile $crateArchive
}
if ((Get-FileHash -LiteralPath $crateArchive -Algorithm SHA256).Hash -ne "04E1EDE9F667CF0963CD268C308F547E66A23B66F756EF55BF638C097B516504") {
    throw "gpui-pre-windows-0.3.16.crate SHA-256 mismatch"
}
$pythonExe = py -3 -c "import sys; print(sys.executable)"
& ".\scripts\build_release.ps1" -PythonExe "$pythonExe"
& "$pythonExe" -B "scripts\release_build.py" --verify
```

Windows 后端通过 [本地补丁](ui_host/gpui_shell/patches/gpui-pre-windows/README.md) 控制静默时的重绘。首次构建还需要原始 `gpui-pre-windows-0.3.16.crate`。构建脚本会校验压缩包摘要，在构建输出目录展开并应用补丁。统一入口合并清单，将六个程序、资源和便携标记汇入 `bin\release`。每次构建使用源码 SHA-256 和独立标识，校验 PE 资源、时间戳及文件摘要。增量编译目录里的单独程序只供链接和测试。

离线 OCR 的集成测试另需准备[八个模型](OCR_MODELS.md)，放在 `.build\ocr-models\`。便携版使用主程序同级的 `models\`，可将增强包直接解压到程序目录。模型不包含在源码树内。分发前须确认模型版本、摘要及再分发条件。

## 验证

原生验收器位于 `tests/physical_e2e`，`--self-test` 只运行离线检查。交互测试会注入键鼠操作、显示窗口并使用剪贴板，请仅在专用的空白测试会话中运行。验收器与测试夹具仅供开发使用。

```powershell
ctest --test-dir ".build\integrated" --output-on-failure
cargo test --release --locked --offline -p rust_content
cargo test --manifest-path "ui_host\gpui_shell\Cargo.toml" -p gpui-pre-windows --lib --locked --offline -j 1
cargo test --manifest-path "ui_host\gpui_shell\Cargo.toml" --workspace --locked --offline -j 1
py -3 -B "scripts\gates\check_all.py"
```

提交前运行 `py -3 -B "scripts\gates\check_all.py"` 执行架构、UX、词典与打包单测一键自检（仅确认专用、无人输入且空剪贴板的测试会话后，加 `--with-tests --dedicated-session` 执行完整 Rust/CTest（含物理项）），架构边界见 [核心架构说明](CODEBASE_MAP.md)。集成测试使用单独的便携目录。不要从测试夹具中通配复制可执行文件，部分夹具会使用和生产程序相同的文件名。

搜索基准默认依次运行百万条合成 USN 记录的内存测试、排序分页对照和本地文件检查。可单独用 `--diff` 比较完整排序与剪枝结果，或用 `--real` 在沙盒中创建 128 个文件。后者分别测量已知目录查询和合成日志逐条检查文件可访问性的耗时。两组都从已解析的请求计至返回 JSON，真实卷枚举、跨进程调用和前台窗口显示需要独立计时。

```powershell
cmake --build ".build\integrated" --target coop_search_bench --parallel 1
if ($LASTEXITCODE) { throw "基准程序构建失败" }
$exe = (Resolve-Path ".build\integrated\modules\search_omni\coop_search_bench.exe").Path
$sandbox = New-Item -ItemType Directory -Path (".build\search-bench-" + [guid]::NewGuid().ToString("N"))
New-Item -ItemType File -Path (Join-Path $sandbox.FullName "portable.flag") | Out-Null
Push-Location -LiteralPath $sandbox.FullName
try {
    & $exe
    if ($LASTEXITCODE) { throw "搜索基准未通过" }
} finally {
    Pop-Location
}
```

### 隔离桌面上的原生连击测试

关闭其他 Co-op Tools 实例。独立测试器当前绑定开发目录 `F:\Co-op tools`，仅接受 `bin\release` 下的便携程序。测试器会拒绝已有数据的目录，请保留原有数据。以下命令沿用上面的 MSVC 环境。

```powershell
cmake -S "tests/native_stress" -B ".build/native_stress" -G Ninja "-DCMAKE_BUILD_TYPE=Release"
cmake --build ".build/native_stress"
ctest --test-dir ".build/native_stress" --output-on-failure
py -3 -B "scripts/release_build.py" --verify
if ($LASTEXITCODE) { throw "源码或程序指纹不匹配" }
& ".build/native_stress/coop_stress_runner.exe" --run smoke
```

| 单项参数 | 检查内容 |
| --- | --- |
| `smoke`、`focus` | 主窗口、搜索、预览、剪贴板、托盘和命令面板。失焦测试发送定向窗口消息，前台鼠标点击需另测。 |
| `search` | 在本机 C、D、E、F 四盘选取文件，仅按文件名查询，再核对路径和文件身份。测试归档含本机索引，请勿对外分享。 |
| `matrix`、`cross` | 7 个入口分别以 5、15、30 毫秒为目标间隔各触发 50 次，再单独运行 2,000 次交叉触发。查阅实际发送间隔及宿主回执。 |
| `fault`、`theme` | 检查管道帧异常后的恢复、外观设置写入前后的句柄与窗口资源。主题实际渲染需另核对截图。 |

每次只运行一个参数。报告位于 `.build/native_stress/run-*/result.json`，核对 `section_ok`、`failures`、进程退出码和 Job 剩余进程数。运行 `py -3 -B "tests/auxiliary_windows/themes.py"` 可采集中英两种语言的四套首页主题图。

前台桌面压力测试会切换输入桌面并占用剪贴板。请先阅读[专用桌面说明](tests/stability_soak/runner/README.md)。离线自测只检查测试工具和故障处理，完整验收需核对真实操作记录、逐轮资源曲线与 `release_pass`。

### 从搜索打开预览的回归检查

在 Windows 交互会话中运行 [辅助窗口检查](tests/auxiliary_windows/verify.py)。使用 Python 3.13 或更高版本，确保 `py -3` 对应的环境已安装 pywin32 和 Pillow。传入项目 `bin\release` 目录，以及独立保存的六程序基线 JSON。基线是对象数组，每个对象含文件名 `name`、字节数 `size` 和十六进制摘要 `sha256`。验证器会复查源码与构建指纹。

```powershell
py -3 -B "tests\auxiliary_windows\verify.py" "bin\release" ".build\integrated\baseline-release.json"
```

也可以从仓库根目录用独立的 CTest 工程运行同一组检查。

```powershell
. ".\scripts\env_msvc.ps1"
cmake -S "tests/auxiliary_windows" -B ".build/g18/ctest-release" -G Ninja "-DAUX_CANDIDATE=bin/release" "-DAUX_BASELINE=.build/integrated/baseline-release.json"
ctest --test-dir ".build/g18/ctest-release" -R "^search_quicklook$" -j 1 --output-on-failure
```

脚本在隐藏桌面分别验证首次空格预览、复用已有预览窗、连续两次按空格，以及清空输入后重新检索。结果保存在 `.build\g18` 下的独立目录。通过时进程退出码为 0，报告中四项 `ok` 均为真。如果输入桌面或系统剪贴板序号在测试中发生变化，脚本会停止并清理测试进程。此时请查看该次报告的 `before`、`after` 和 `active_after_cleanup` 字段以确认现场。该检查使用隔离的搜索数据源，完整桌面验收另行执行。

### 工作台、进程生命周期与前台验收

以下命令只使用当前构建。基线文件和六个程序须来自同一次构建。隐藏桌面检查需要交互式 Windows 会话、Python 3.13、pywin32、Pillow 和 NumPy。关闭其他 Co-op Tools 宿主后逐项执行，每次确认上一项已完成清理。

```powershell
. ".\scripts\env_msvc.ps1"
py -3 -B "tests\ocr_workbench\verify.py" --self-test
py -3 -B "tests\ocr_workbench\verify.py" --hidden-build release
& ".\tests\host_lifecycle\run.ps1" -BuildId release -PythonExe "$pythonExe"
```

识字检查在四种主题下分别测试增强模型和系统回退。表格识别完成后，控制器在同一宿主中再次提交空白图片，核对识字窗口复用、结果事件及画面变化。独立空白图片用例另起宿主，核对无文字结果。对照图和原始时序保存在 `.build\ocr-ux`，另可运行 `py -3 -B "tests\ocr_workbench\audit.py" <本轮目录名>` 生成图集。

生命周期报告位于 `.build\ux-life`。其中 `visible_ms` 仅表示窗口可见，`pixel_ms` 包含客户区回读开销。记录首次在新目录运行的结果时，同时标明路径是否已经使用过。前台验收必须另行核对按键到有效内容出现的时间。

在专用会话实跑前，可先检查前台采集器和压力测试守卫。这两条命令不会发送按键。

```powershell
$candidate = "bin\release"
$baseline = ".build\integrated\baseline-release.json"
& ".\scripts\run_ux_capture.ps1" -SelfTest -Candidate $candidate -Baseline $baseline
& ".\scripts\run_isolated_soak.ps1" -SelfTest -Candidate $candidate -Baseline $baseline
```

两个入口的 `-Run` 都需要独占输入桌面。只能在无人使用、剪贴板为空且无所有者的独立测试会话中逐个运行。另建桌面仍会共享窗口站的剪贴板。`-UseClipboard` 只为兼容旧脚本保留，不会允许读取、备份或清空已有内容。每次结束都要核对两层守卫的 Job、原桌面和剪贴板回执。发现外部输入或归属不明时立即停止，测试图片可能留在测试会话中。详见[守卫说明](tests/stability_soak/runner/README.md)。

## 许可和来源

请查阅 [GPL-3.0](LICENSE)、[链接例外](LICENSE-EXCEPTION.md)、[上游与第三方说明](NOTICE.md) 及 [依赖和许可文本索引](THIRD_PARTY_NOTICES.txt)。
