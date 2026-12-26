# Co-op Tools — CODEBASE_MAP

从症状反查文件见第 5 节，按命令键查注册实现见第 4 节。第 2 节先介绍各层职责，末尾按完整路径列出文件、入口和线程。

维护时先更新人工说明、线程归属、快捷键和排障路径，再运行 `py -3 -B scripts/gates/update_codebase_map.py`。加 `--check` 可只读检查生成区。最后运行 `py -3 -B scripts/gates/verify_architecture.py` 检查地图和架构规则。

## 1. 六层架构与单向依赖总图

```
L5  apps/ + ui_host/                   应用与 UI 外壳：CoopTools 主宿主、SearchService、CLI、GPUI 120Hz 外壳、PhotoViewer
        │  （仅允许向下依赖 L4 register.h 及 L3/L2/L1/L0；严禁 L5 子应用之间横向互引）
        ▼
L4  modules/<12 域>/                   业务功能模块：仅暴露 register.h，src/ 完全私有；兄弟域零横向互引，跨域只走 CommandBus
        │  （仅允许向下依赖 L3/L2/L1/L0；严禁借共享可变全局变量或枚举兄弟私有窗口类横向耦合）
        ▼
L3  crates/rust_content/ + libs/ui_d2d/ 领域服务层：Rust SIMD 全文/编码/线性正则计算服务 + Direct2D 双主题/SVG几何/胶囊/HUD 渲染服务
        │  （同层 rust_content 与 ui_d2d 严格物理隔离零互引；仅允许向下依赖 L2/L1/L0）
        ▼
L2  include/coop/ + libs/plugin_sdk/   跨模块契约与 IPC：ToolId(1..32)、IToolModule、CommandBus、KernelIpc v1、SettingsSchema、RustContentKernel C ABI
        │  （无业务可变全局状态；仅允许向下依赖 L1/L0）
        ▼
L1  libs/platform_win/                 基础平台设施：DWM Mica、D3D11+D2D1.3+DComp 合成宿主、按需 VSyncClock、HookBus、当前用户 SID DACL 命名管道
        │  （仅允许向下依赖 L0）
        ▼
L0  libs/foundation/                   纯公共底座：RAII UniqueHandle/ComPtr、Result、Arena、SPSC/MPMC 无锁队列、SingleFlightGate、StringPool、水位与崩溃捕获
```

| 层级 | 允许依赖的目标层 | 绝对禁止的违规依赖（由 `scripts/gates/verify_architecture.py` 强制门禁拦截） |
|---|---|---|
| **L5 (`apps/*`, `ui_host/*`)** | L4 `modules/*/register.h`、L3、L2、L1、L0 | 禁止包含 L4 `modules/*/src/*` 私有头；禁止 `apps/A` 与 `apps/B` 或 `ui_host/C` 跨应用互引 |
| **L4 (`modules/<12 域>`)** | L3、L2、L1、L0 | 禁止反向引用 L5；禁止兄弟模块 `modules/A <-> modules/B` 互引或 CMake 互链；禁止硬编码操纵兄弟模块私有 `HWND` 类名 |
| **L3 (`crates/rust_content`, `libs/ui_d2d`)** | L2、L1、L0 | 禁止反向引用 L4/L5；禁止 `rust_content` 与 `ui_d2d` 同层互引 |
| **L2 (`include/coop`, `libs/plugin_sdk`)** | L1、L0 | 禁止反向引用 L3/L4/L5；禁止在契约头声明业务横向可变全局变量（如已拔除的 `CleanPaste.h`） |
| **L1 (`libs/platform_win`)** | L0 | 禁止反向引用 L2/L3/L4/L5 |
| **L0 (`libs/foundation`)** | 仅标准库与系统底层 API | 禁止反向引用 L1–L5 任何模块 |

全局红线：禁止常驻高频 `WM_TIMER` / 空转 `Sleep` 轮询、禁止生产运行时监听任何 TCP/UDP 端口（`0` 网络监听端口）、禁止生产运行时拉起外部脚本解释器、禁止单字文本伪图标与写死宽度按钮、禁止向 `C:` 盘写入任何构建缓存或临时文件。

### 1.1 构建和运行入口

- 根 `CMakeLists.txt` 依次引入基础库、Rust 内容库、D2D、插件 SDK，再由 `coop_add_children` 扫描 `modules/` 和 `apps/`。`ui_host/photo_viewer` 走 CMake。`ui_host/gpui_shell` 使用独立 Cargo 工作区。
- `apps/coop_tools_host/CMakeLists.txt` 按可用目标生成构建目录中的 `domains.inc`。`apps/coop_tools_host/main.cpp` 的 `Desktop` 先调用 `register_apps`，再调用 `register_domains`。若工具缺失，先查目标是否存在，再看注册失败列表。
- 宿主从 `wWinMain` 进入托盘消息泵。GPUI 与 CLI 是伴随程序。内核命令走 `CoopTools.Kernel.v1`，查询走 `CoopTools.Search.v1`。搜索服务按需运行。`portable.flag` 使宿主数据落入程序目录下的 `data`。

### 1.2 集成验证范围

唯一运行目录是 `bin/release`。从 `scripts/build_release.ps1` 进入，先计算源码指纹，再给五个原生程序和 GPUI 写入同一构建标识。由 `scripts/release_build.py` 校验 PE、合并后的清单和资源，输出 `.build/integrated/baseline-release.json` 和 `fingerprint-release.json`。检查旧程序误启动时，先用 `--verify`，再核对实际进程路径。任何历史编号目录均不作为本次验收输入。

| 排障场景 | 入口、线程与所有权 |
|---|---|
| 连按丢请求、退出时再次派发 | `libs/plugin_sdk/CommandBus.cpp` 在 UI 线程保护模块表。宿主 `apps/coop_tools_host/ipc.cpp` 持有请求队列，用 `libs/foundation/include/coop/SingleFlightGate.h` 的可移动租约将占用期延长到异步交接完成。异常转储查便携目录 `data/crash`。 |
| 普通权限只搜到命令 | 依次查 `ui_host/gpui_shell/crates/coop_shell/src/views/search_engine.rs`、`modules/search_omni/src/engine.cpp` 和 `modules/search_omni/src/fixed_index.cpp`。后台线程枚举固定卷、监听目录变化并保存 `file_index.bin`。查询读取目录快照，UI 区分 `userReady` 和 `userFullReady`。可见且未完成的查询才需要刷新。 |
| 搜索和预览误关、剪贴板外点不关 | GPUI 主线程在 `standby.rs` 注册和恢复，`focus_dismiss.rs` 与 `focus_dismiss_gpui.rs` 协调分组和代际。`focus_dismiss_win32.rs` 负责不激活窗口的事件转发。先确认是否钉住，再查隐藏和恢复记录。 |
| 检验连击与窗口退出 | `tests/native_stress/runner.cpp` 启动隔离桌面，`session.hpp` 管理进程、Job 和夹具，`protocol.hpp` 校验真实查询，`surfaces.hpp` 检查窗口，`workloads.hpp` 记录输入节拍、资源与监听端点。单项结果位于 `.build/native_stress/run-*/result.json`。 |

测试入口见 [README](README.md#验证)。隔离桌面的消息测试无法确认物理键状态或真实鼠标命中。

## 2. 全仓目录与核心文件职责矩阵

### 2.1 根目录

| 路径 | 职责 |
|---|---|
| `CMakeLists.txt` | x64 MSVC、C++20、Release /MT、/W4 /WX、/utf-8。`COOP_BASE_ONLY` 仅建 foundation 与 platform_win。完整构建由 `build_rust_content` 产出 Rust 静态库，`coop::rust_content` 提供链接接口。 |
| `Cargo.toml` | 根 Cargo 工作区，仅成员 `crates/rust_content`，排除 `ui_host/gpui_shell`（后者自带工作区） |
| `Cargo.lock` | 根工作区锁文件，仅含本仓 `rust_content`，零 crates.io 依赖 |
| `vcpkg.json` | 可选特性 media、vision 和 support，未请求特性时不下载 |
| `scripts/build_static_deps.ps1` | 固定工具版本和依赖基线，隔离下载与编译目录。用 -PlanOnly 检查安装计划 |
| `scripts/triplets/` 和 `scripts/triplets/x64-windows-static.cmake` | 选择 x64 Release、静态库和静态 CRT |
| `LICENSE` | GNU GPL v3.0 全文 |
| `LICENSE-EXCEPTION.md` | 上游 GPL §7 Windows 系统/运行时链接例外原文 + Co-op Tools 扩展声明 |
| `NOTICE.md` | 上游衍生致谢、第三方资产/构建/Rust 依赖 SPDX 表与待核查项 |
| `.gitignore` | 忽略 `.build/`、`.cargo_target/`、`dist/`、`__pycache__/`、`*.pdb`、`*.obj`、`*.dmp` |

### 2.2 L0 — libs/foundation/

| 路径 | 职责 |
|---|---|
| `libs/foundation/CMakeLists.txt` | 静态库 `coop::foundation`，链接 dbghelp/psapi/user32；测试 `foundation_tests` |
| `libs/foundation/include/coop/foundation.h` | `Result<T,E>`、`ComPtr`、`UniqueHandle`、`Arena`(pmr monotonic)、`ScratchBuffer<N>`、`GenerationalHandle`、`StringPool`、`SpscQueue`、`MpmcQueue`、DPI 换算、`long_path`、`Watermarks probe()`、`CrashCapture::install/capture` |
| `libs/foundation/src/foundation.cpp` | 实现：长路径规范化、进程资源水位采样（句柄/GDI/USER/工作集/提交）、本地 MiniDump 崩溃产物捕获（无网络符号服务器） |
| `libs/foundation/tests/foundation_tests.cpp` | L0 单元测试，CTest 超时 45s |

### 2.3 L1 — libs/platform_win/（基础平台设施）

| 路径 | 职责 |
|---|---|
| `libs/platform_win/CMakeLists.txt` | 静态库 `coop::platform_win`，链接 foundation、dwmapi、d2d1、dwrite、dcomp、dxgi、d3d11、advapi32；测试 `platform_win_tests` |
| `libs/platform_win/include/coop/platform_win.h` | `apply_mica`、`CompositionHost`（D3D11+D2D1.3+DComp，generation 变更重建设备资源）、`VSyncClock`（按需请求/取消，零空转）、`InputEvent`、`HookBus`（SpscQueue<4096> 零分配低级钩子，drop 计数）、`create_user_pipe`/`open_user_pipe`（当前用户 SID DACL） |
| `libs/platform_win/src/platform_win.cpp` | 上述 Win32/DWM/DirectComposition/钩子/命名管道实现 |
| `libs/platform_win/tests/platform_win_tests.cpp` | L1 测试，CTest 超时 45s |

### 2.4 L2 — include/coop/ 与 libs/plugin_sdk/（跨模块契约、C ABI 与 IPC）

| 路径 | 职责 |
|---|---|
| `include/coop/ToolId.h` | `ToolId` 枚举 1–32、`ToolInfo{id,key,module}`、`kTools`、`FindTool(id/key)` |
| `include/coop/PluginSdk.h` | `Status`、`TrimLevel`、`PowerState`、`Summon/Dismiss/TrimMemory/PowerStateChange` 变体、`IToolModule` 生命周期接口、`CommandBus`（Register/Unregister/Contains/Dispatch） |
| `include/coop/KernelIpc.h` | GPUI 本地命令线格式 v1 与 C 适配器 `coop_dispatch_frame_v1` |
| `include/coop/KernelIpc.hpp` | C++ 帧编解码与分发封装（20 字节头、小端、长度校验） |
| `include/coop/SettingsSchema.h` | 配置 Schema v1 与不可变 UI 元数据；`coop_settings_v1`、`coop::FindSetting` |
| `include/coop/RustContentKernel.h` | 纯 C ABI 声明：编码探测、ASCII/精确字节搜索、UTF-16 文档匹配、映射文本扫描、正则编译/匹配/释放 |
| `include/coop/PhysicalInput.h` | 受控隔离桌面（`CoopSoak-{GUID}`）一次性物理输入票据校验契约 |
| `libs/plugin_sdk/CMakeLists.txt` | 静态库 `coop_plugin_sdk`（CommandBus.cpp、SettingsSchema.cpp、KernelIpc.cpp）与测试 |
| `libs/plugin_sdk/CommandBus.cpp` | 同步分发与安全生命周期转换（唯一所有权槽位、重入保护 Busy） |
| `libs/plugin_sdk/KernelIpc.cpp` | 长度校验小端 IPC 帧实现，无保留视图/分配 |
| `libs/plugin_sdk/SettingsSchema.cpp` | 341 项迁移设置元数据 + 扩展（保留上游 settings_model 版权注释） |
| `libs/plugin_sdk/KernelTests.cpp` | SDK 不变量测试（Release 安全） |
| `libs/plugin_sdk/ContentAbiTests.c` | Rust 内容内核 C ABI 测试 |
| `libs/plugin_sdk/gpui_ipc.rs` | GPUI 客户端本地协议 v1 编解码（`encode` / `decode_ack`，调用方提供复用缓冲） |

### 2.5 L3 — crates/rust_content/ 与 libs/ui_d2d/ 及 assets/（领域服务层）

| 路径 | 职责 |
|---|---|
| `crates/rust_content/Cargo.toml` | crate `rust_content` 0.1.0，GPL-3.0-only，staticlib+rlib（零外部 crate，实现 L2 `RustContentKernel.h`） |
| `crates/rust_content/src/lib.rs` | 模块根与 `coop_rs_*` 导出；保留上游版权注释 |
| `crates/rust_content/src/constants.rs` | 不可变阈值、缓冲预算、取消掩码（源自上游同名模块） |
| `crates/rust_content/src/encoding.rs` | BOM / UTF-8 / GBK / UTF-16LE/BE 编码探测 |
| `crates/rust_content/src/simd.rs` | SSE2/标量 ASCII 大小写不敏感搜索原语 |
| `crates/rust_content/src/matcher.rs` | 零行分配多词 AND 匹配器 |
| `crates/rust_content/src/regex.rs` | 线性时间正则引擎（C ABI 句柄） |
| `crates/rust_content/src/snippet.rs` | UTF-16 片段清理与代理对安全上下文窗口 |
| `crates/rust_content/src/ffi.rs` | C ABI 导出，对应 `include/coop/RustContentKernel.h` |
| `crates/rust_content/src/regression.rs` | 全文检索回归，含 GBK 尾字节伪匹配、跨块检索与取消 |
| `libs/ui_d2d/CMakeLists.txt` | 静态库 `coop_ui_d2d`（可独立 CMake 工程）；测试选项 `COOP_UI_D2D_BUILD_TESTS` |
| `libs/ui_d2d/include/coop/ui_d2d/ThemeTokens.h` | Clay/Blue × Light/Dark/System 正交令牌、圆角、字重、噪点规格（纯值类型，无堆分配） |
| `libs/ui_d2d/include/coop/ui_d2d/IconRegistry.h` | 24×24 纯几何 SVG 图标编译期注册表（品牌/导航/工具/动作），任意线程只读 |
| `libs/ui_d2d/tools/` 和 `libs/ui_d2d/tools/gen_icons.py` | 离线生成图标和几何数据，运行时不依赖 Python |
| `libs/ui_d2d/include/coop/ui_d2d/SvgPathGeometry.h` | SVG 1.1 path 解析 → `ID2D1PathGeometry` 与设备无关几何缓存绘制器 |
| `libs/ui_d2d/include/coop/ui_d2d/DynamicPillLayout.h` | DirectWrite 单行 nowrap 动态文本 + 键帽 Pill 测量与绘制，绝不折行 |
| `libs/ui_d2d/include/coop/ui_d2d/NoiseBrush.h` | 64×64 预乘 BGRA 纸感噪点生成与 `ID2D1BitmapBrush` 缓存 |
| `libs/ui_d2d/include/coop/ui_d2d/HudAvoidanceEngine.h` | 多屏混合 DPI HUD 摆放避让求解（障碍/光标/任务栏） |
| `libs/ui_d2d/src/ThemeTokens.cpp` | 令牌表实现 |
| `libs/ui_d2d/src/IconRegistry.cpp` | 图标查询实现 |
| `libs/ui_d2d/src/IconData.inc` | 图标 path 数据表（由 assets/icons 生成） |
| `libs/ui_d2d/src/SvgPathGeometry.cpp` | SVG path 解析与缓存 |
| `libs/ui_d2d/src/DynamicPillLayout.cpp` | 动态测量与绘制 |
| `libs/ui_d2d/src/NoiseBrush.cpp` | 噪点生成/画刷 |
| `libs/ui_d2d/src/HudAvoidanceEngine.cpp` | 避让求解器 |
| `libs/ui_d2d/tests/test_ui_d2d.cpp` | L3 视觉领域服务验证测试 |
| `assets/brand/`（coop.svg、coop_blue.svg、coop_mark.svg、coop.ico） | 原创双生咬合几何徽标母版与多尺寸图标 |
| `assets/icons/` 和 `assets/icons/tool-map.json` | SVG 图标与工具键映射，清单见 `assets/icons/manifest.json` |

### 2.6 L4 — 业务域

各域从 `modules/<域>/register.h` 声明的 `Register(CommandBus&)` 进入。`src/` 放私有实现，测试通常在 `tests/`，窗口手势域用 `modules/window_gesture/tests.cpp`。待办域另有 CLI 离线入口 `DispatchLocalJson`。下表按数据流说明分工，具体入口与测试路径见 2.9。

| 目录 | 核心职责与协作边界 |
|---|---|
| `modules/search_omni` | 每工具保留最新请求，`Engine::run` 校验查询并协调用户索引、NTFS 日志、拼音表达式和 Rust 全文匹配。QuickLook 可转看图器。 |
| `modules/capture_snip` | 选区浮层协调桌面复制、WGC 回退和 HDR 映射。标注文档管理撤销与笔画拆分，PNG 与剪贴板导出共用预览。 |
| `modules/capture_scroll` | 手动接管与自动滚轮共享抓取控制器。多带匹配剔除固定行，拼接器用磁盘暂存并流式输出 BMP。 |
| `modules/capture_pin` | 剪贴板或文件转贴图。窗口处理缩放、穿透和分组，图像层管理动画合成与冷存储恢复。 |
| `modules/capture_studio` | 显示器采集与 WASAPI 共用 QPC 时钟。FFmpeg 处理缓存与导出，时间线管理字幕、波形、镜头和剪辑。 |
| `modules/ocr_translate` | 管理图像作业与结果交接。识别走模型或系统 OCR，表格层重建 Markdown/CSV，翻译层协调本地词表和外部引擎。 |
| `modules/clipboard_input` | 监听与格式过滤先于持久化。原生层处理保焦粘贴和拖放，短语展开器检查密码控件并匹配后缀。 |
| `modules/window_gesture` | 钩子泵驱动手势、映射和窗口切换。Lua 每请求独立限额，`CoopTools_KeyGuard` 处理父进程退出时中断的修饰键批次。 |
| `modules/file_dialog` | 对话框策略、Explorer 跟踪与路径记忆支持跳转。占用扫描和受保护解锁独立处理，远程键状态由 RemoteMaster 协调。 |
| `modules/present_assist` | 聚光灯状态机处理双 Ctrl 和摇动，按键显示负责组合键和隐私过滤。覆盖层持有 D2D 与放大资源。 |
| `modules/todo_sync` | `TodoStore` 协调 WAL、跨进程锁和任务操作。离线 `.ctpack` 路径分离构建、校验、深合并与密钥保护。 |
| `modules/dev_inspector` | 取色与对比度、端口属主与进程确认、电源请求与暗屏、音频与清洗粘贴共用瞬态 HUD。 |

| 路径 | 职责 |
|---|---|
| `modules/capture_studio/src/studio_state.h` | 录制与编辑状态、按钮模型和撤销栈。 |
| `modules/capture_studio/src/studio_border.h`、`modules/capture_studio/src/studio_border.cpp` | 维护选区外侧的四条录制边框。 |
| `modules/capture_studio/src/studio_selection.h`、`modules/capture_studio/src/studio_selection.cpp` | 跨屏框选、窗口拾取与八点调整。 |
| `modules/capture_studio/src/studio_clock.h` | 播放时钟、预览请求合并与 D2D 缓存。 |
| `modules/capture_studio/src/studio_editor.h` | 声明编辑会话、交互与绘制入口。 |
| `modules/capture_studio/src/studio_editor_layout.cpp` | 编辑区布局、浮层与复制输出文件。 |
| `modules/capture_studio/src/studio_editor_input.cpp` | 编辑器命中测试、鼠标、快捷键与输入法。 |
| `modules/capture_studio/src/studio_editor_paint.cpp` | 绘制画面、胶片条与缩放轨道。 |
| `modules/capture_studio/src/studio_i18n.h` | 录制与编辑文案及错误格式化。 |
| `modules/capture_studio/tests/regression.cpp` | 布局、快捷键、覆盖、导出与边框回归测试。 |
| `modules/clipboard_input/src/summarizer.h`、`modules/clipboard_input/src/summarizer.cpp` | 限长提取 HTML、RTF 和文件列表摘要，保留原始载荷。 |
| `modules/clipboard_input/src/thumb_wic.h`、`modules/clipboard_input/src/thumb_wic.cpp` | 校验图像尺寸，在工作线程内存中生成 PNG 预览。 |
| `modules/file_dialog/src/lock_i18n.h` | 文件占用窗口的本地化文案。 |
| `modules/ocr_translate/src/layout_rules.h` | 标记图像翻译时应保留的原文片段。 |
| `modules/ocr_translate/src/result_json.h` | 将 OCR 作业结果序列化为 UTF-8 JSON。 |
| `modules/ocr_translate/tests/http_cancel.h` | 验证同步发送取消后的句柄释放顺序与返回值。 |
| `modules/present_assist/src/overlay_surface.h` | 为分层窗口复用预乘 BGRA 缓冲区。 |
| `modules/present_assist/src/presentation_monitor.h` | 按屏幕坐标查询显示器边界与缩放比例。 |
| `modules/present_assist/tests/keycast_sandbox.h` | 无窗口回放按键并捕获绘制调用。 |
| `modules/search_omni/src/thread_qos.h` | 为后台索引线程启用 EcoQoS。 |
| `modules/window_gesture/src/gesture_i18n.h` | 手势窗口的本地化文案。 |

### 2.7 L5 — ui_host/ 与 apps/

#### 2.7.1 ui_host/gpui_shell/（Rust GPUI 120Hz 外壳，独立 Cargo 工作区）

| 路径 | 职责 |
|---|---|
| `ui_host/gpui_shell/Cargo.toml` | 独立 Cargo 工作区（成员 crates/coop_shell），release lto=thin、panic=unwind |
| `ui_host/gpui_shell/rust-toolchain.toml` | 固定工具链 |
| `ui_host/gpui_shell/Cargo.lock` | 784 包（783 registry + 本仓），依赖 gpui-kit 0.13.0、windows 0.58 |
| `ui_host/gpui_shell/crates/coop_shell/Cargo.toml` | crate `coop_gpui_shell`，lib + bin `CoopTools_GpuiShell` |
| `ui_host/gpui_shell/crates/coop_shell/build.rs` | 使用本地 Windows SDK 编译图标与版本资源 |
| `ui_host/gpui_shell/crates/coop_shell/src/lib.rs` | 库根，重导出各模块；沙盒 trace 开关 |
| `ui_host/gpui_shell/crates/coop_shell/src/main.rs` | 可执行入口：初始化 gpui-kit 应用并打开主窗口 |
| `ui_host/gpui_shell/crates/coop_shell/src/theme.rs` | Clay/Blue × Light/Dark/System 令牌解析与 gpui-kit 主题桥 |
| `ui_host/gpui_shell/crates/coop_shell/src/typography.rs` | 字号/字重 400/600 策略、等宽数字、字体回退解析 |
| `ui_host/gpui_shell/crates/coop_shell/src/assets.rs` | AssetSource：加载 assets/brand 与 assets/icons，内置几何 SVG 兜底 |
| `ui_host/gpui_shell/crates/coop_shell/src/spring.rs` | 120Hz 按需休眠弹簧求解、导航弹性指示、按钮按压弹簧、减弱动画 |
| `ui_host/gpui_shell/crates/coop_shell/src/catalog.rs` | 导航分类与 32 工具目录、筛选函数 |
| `ui_host/gpui_shell/crates/coop_shell/src/command_palette.rs` | Ctrl+K 命令面板状态、模糊过滤、执行派发 |
| `ui_host/gpui_shell/crates/coop_shell/src/shell_view_tests.rs` | 命令面板快捷键与分组导航位置回归测试 |
| `ui_host/gpui_shell/crates/coop_shell/src/shell_view.rs` | 1120×740 主壳视图：Mica 侧栏、弹簧导航、双主题、Ctrl+K |
| `ui_host/gpui_shell/crates/coop_shell/src/host_events.rs` | 独立于内核 worker 接收已校验主机事件（`Events::start/next`） |
| `ui_host/gpui_shell/crates/coop_shell/src/hotkeys.rs` | 编解码用户配置的快捷键，宿主另行发布实际绑定 |
| `ui_host/gpui_shell/crates/coop_shell/src/i18n.rs` | 16 语种词典加载器（读取 `resources/i18n/locales/*.json`），`I18nCatalog`/`LOCALE_SPECS`/`resolve_locale` |
| `ui_host/gpui_shell/crates/coop_shell/src/kernel_ipc.rs` | 本地命名管道 IPC 客户端（`CoopTools.Kernel.v1` 协议：`KernelIpcClient`/`KernelCommand`/`encode`/`decode_ack`） |
| `ui_host/gpui_shell/crates/coop_shell/src/pipe.rs` | SID 本地命名管道客户端，含服务端身份校验与有界 I/O（`connect`/`TimedPipe`） |
| `ui_host/gpui_shell/crates/coop_shell/src/settings_store.rs` | 便携/沙盒安全设置持久化与实时热键冲突检测（`SettingsStore`/`SettingsSnapshot`/`StorageMode`/`HotkeyConflict`） |
| `ui_host/gpui_shell/crates/coop_shell/src/win32_host.rs` | 只读系统探测（深色模式、减弱动画、内存、DXGI/WARP）与自身窗口 Mica 设置 |
| `ui_host/gpui_shell/crates/coop_shell/src/tests.rs` | 外壳单元测试（4 主题、32 键、16 语种、IPC v1、沙盒、冲突检测） |
| `ui_host/gpui_shell/crates/coop_shell/src/primitives/mod.rs` | 原语模块根与导出 |
| `ui_host/gpui_shell/crates/coop_shell/src/primitives/button.rs` | 零折行自适应按钮/键帽/开关等按钮原语 |
| `ui_host/gpui_shell/crates/coop_shell/src/primitives/list.rs` | 圆角裁剪缩进分隔线列表与虚拟列表 |
| `ui_host/gpui_shell/crates/coop_shell/src/primitives/switch.rs` | 40×20 开关原语 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/mod.rs` | 视图根模块与 辅助窗口集成钩子（`AuxiliarySurfaceKind`/`SharedShellContext`/`AuxiliarySurfaceView`）；辅助视图按 cfg 特性选择编译 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/nav.rs` | 48px 纯净标题栏、248px Mica 侧栏（340ms 弹簧指示条）与 Ctrl+K 面板渲染 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/home.rs` | 首页仪表盘：时段问候、2 列 176px 点阵舞台大卡与单层列表 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/module_pages.rs` | 5 大功能模块页，覆盖 32 个规范 ToolId |
| `ui_host/gpui_shell/crates/coop_shell/src/views/settings.rs` | 设置页：正交双主题、16 语种、沙盒、本机集成、热键 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/settings_sections.rs` | 设置子区：三步交互沙盒、绿色便携集成、热键冲突提示 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/search.rs` | 全局秒搜 GPUI 视图（6 类拖拽排序、虚拟列表、`:port`/`:kill`） |
| `ui_host/gpui_shell/crates/coop_shell/src/views/search_engine.rs` | 秒搜引擎：`Search.v1` 管道客户端、6 类顺序、无服务回退、`:port`/`:kill` |
| `ui_host/gpui_shell/crates/coop_shell/src/views/quicklook.rs` | 空格多格式 QuickLook 预览窗（虚拟化内容与 IPC 动作） |
| `ui_host/gpui_shell/crates/coop_shell/src/views/quicklook_preview.rs` | 有界多格式预览解码器（代码/Markdown/JSON/CSV/图片/十六进制） |
| `ui_host/gpui_shell/crates/coop_shell/src/views/tray.rs` | 托盘 Bento 快捷菜单（Awake、夜间暗屏、音频/麦克风、取色、工具坞） |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard.rs` | Alt+V 虚拟滚动剪贴板抽屉与内嵌文本扩展器视图 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_media.rs` | 缩略图调度、PNG 解码、图像缓存与列表摘要。 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_preview.rs` | 绘制可折叠的文本、图片与文件详情预览区。 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_panels.rs` | 剪贴板列表行和短语管理面板 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_client.rs` | 剪贴板/文本扩展器 IPC 协议客户端、回复管道读取与 NOACTIVATE 辅助 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_fields.rs` | 剪贴板搜索、重命名和短语编辑的输入法与焦点处理 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/superpanel.rs` | 长右键上下文 SuperPanel 浮动 Bento 启动器视图 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/superpanel_model.rs` | 前台上下文探测、上下文动作注册表与 SuperPanel 固定项存储 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/todo.rs` | 原生待办与离线 `.ctpack` 备份/同步 GPUI 窗口（ToolId::TodoSync=28） |
| `ui_host/gpui_shell/crates/coop_shell/src/views/todo_client.rs` | TodoSync IPC 协议模型、JSON 构建器与 SID 回复管道服务端 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/translator.rs` | `open_translator` 打开翻译与 OCR 窗口，`TranslatorWindowView` 管理草稿和取消 |
| `ui_host/gpui_shell/crates/coop_shell/src/views/translator_client.rs` | OCR(12)/Translate(13) IPC 载荷、目录监听结果读取器与设置 URI 守卫（`OcrTranslateResult`/`JobWatcher`/`open_region_settings`） |

#### 2.7.2 ui_host/photo_viewer/（独立看图器，C++20，可独立或经根 CMake 构建）

| 路径 | 职责 |
|---|---|
| `ui_host/photo_viewer/CMakeLists.txt` | 定义核心库 `coop_photo_viewer_core`、可执行体 `CoopTools_PhotoViewer`（WIN32，`photo_viewer.rc`）与测试 `coop_photo_viewer_tests`；可选静态 zlib/WebP（`.build/static/x64-windows-static`） |
| `ui_host/photo_viewer/photo_viewer.manifest`、`ui_host/photo_viewer/photo_viewer.rc` | 桌面激活/DPI 清单与图标、版本资源 |
| `ui_host/photo_viewer/src/main.cpp` | `wWinMain` 入口与 CLI 探针模式 |
| `ui_host/photo_viewer/src/decoder_common.*` | 安全分配、零锁 I/O 与降采样辅助 |
| `ui_host/photo_viewer/src/decoder_dispatch.*` | 多态解码分派、缩略图与剪贴板导出（`decode_image_file`/`decode_thumbnail`/`copy_frame_to_clipboard`） |
| `ui_host/photo_viewer/src/decoder_wic.*` | 线程本地 WIC 工厂、EXIF 解析与缺失编解码器回退 |
| `ui_host/photo_viewer/src/decoder_extra.*` | 纯 C++20 QOI、TGA、PNM、BMP 回退解码器 |
| `ui_host/photo_viewer/src/decoder_psd.*` | PSD/PSB 合成解码与 0x040C/0x0409 回退 |
| `ui_host/photo_viewer/src/decoder_anim.*` | GIF（WIC 动画）、WebP（libwebp）、APNG 与 SVG/SVGZ 解码器 |
| `ui_host/photo_viewer/src/viewer_cache.*` | 有界 LRU 缓存与零忙等解码池（`ViewerDecodePool`） |
| `ui_host/photo_viewer/src/viewer_folder.*` | 同目录扫描、自然排序与 UTF 转换 |
| `ui_host/photo_viewer/src/viewer_ipc.*` | CommandBus `Kernel.v1` 客户端与单实例转发（OCR/贴图命令） |
| `ui_host/photo_viewer/src/viewer_layout.*` | 动态 nowrap 胶囊布局与命中测试（`compute_viewer_layout`/`hit_test_viewer_ui`） |
| `ui_host/photo_viewer/src/viewer_renderer.*` | Direct2D 画布、360 全景、阴影与 HUD 渲染（`ViewerRenderer::render`） |
| `ui_host/photo_viewer/src/viewer_app.*` | `DeadlineWaker` 与 `ViewerApp` 窗口生命周期（`ViewerApp::run`） |
| `ui_host/photo_viewer/src/viewer_constants.h`、`ui_host/photo_viewer/src/viewer_math.h`、`ui_host/photo_viewer/src/viewer_types.h` | 常量、数学辅助与领域类型 |
| `ui_host/photo_viewer/tests/photo_viewer_tests.cpp` | C++20 单元与隔离子进程测试（临时沙盒目录） |

#### 2.7.3 apps/

| 路径 | 职责 |
|---|---|
| `apps/coop_tools_host/CMakeLists.txt` | 构建 `coop_host_core`、`CoopTools`（WIN32 主程序，链接已存在的 `coop_<domain>` 并生成 `domains.inc` 调用各域 Register）、沙盒 `coop_host_sandbox`、测试 `coop_host_tests` |
| `apps/coop_tools_host/host.h` | 本地主机服务声明：`Paths`/`locations`/`start`/`register_apps`/`Kernel`/`Shell`/`Hotkeys`/`Binding`/`Fallback`/`Scope` |
| `apps/coop_tools_host/main.cpp` | `wWinMain`：单实例桌面宿主、托盘图标、生命周期路由、域注册（`domains.inc`）、会话/电源通知 |
| `apps/coop_tools_host/ipc.cpp` | SID 受限内核请求与 GPUI 事件（`Kernel::dispatch`/`Shell::show`，启动 `CoopTools_GpuiShell.exe`） |
| `apps/coop_tools_host/launch.cpp` | 解析便携存储与启动固定伴随程序；为 CliMcp/PhotoViewer 注册启动适配器 |
| `apps/coop_tools_host/hotkeys.cpp` | 全局快捷键、回退（PickerChord/Hook/Conflict）与前台让位；读取 `hotkeys.ini` |
| `apps/coop_tools_host/host.rc`、`apps/coop_tools_host/host.manifest` | 应用标识、图标、DPI 清单资源 |
| `apps/coop_tools_host/tests.cpp` | 便携多进程宿主验收（一次性同伴进程），同时作为 GPUI/看图器夹具 |
| `apps/coop_tools_search_svc/CMakeLists.txt` | 构建可选按需搜索进程 `CoopTools_SearchService`（链接 `coop_search_omni`、`platform_win`） |
| `apps/coop_tools_search_svc/main.cpp` | `wmain --serve` 或 `--mft`：按需按用户进程，无 SCM/安装；注册 search_omni 并派发 FileSearch `serve`/`index.mft` |
| `apps/coop_tools_cli/CMakeLists.txt` | 构建 `coop_cli_core`、`coop-tools-cli` 可执行体与 `coop_cli_tests`（沙盒 portable.flag） |
| `apps/coop_tools_cli/src/main.cpp` | `wmain`：`search`/`content`/`status`/`mcp`/`todo`/`pack` 子命令 |
| `apps/coop_tools_cli/src/cli_json.*` | 零依赖 JSON DOM 与解析/序列化（`coop::cli::Json`/`parse_json`） |
| `apps/coop_tools_cli/src/mcp.*` | 只读 stdio JSON-RPC 2.0 MCP 服务（NDJSON 与 Content-Length 两种分帧；工具 `search_files`/`search_content`/`get_index_status`） |
| `apps/coop_tools_cli/src/pipe_client.*` | `CoopTools.Search.v1` SID 保护本地命名管道客户端（`WinPipeSearchBackend`） |
| `apps/coop_tools_cli/src/policy.*` | 零信任 CLI/MCP 安全策略（硬拦截 `.ssh/.env/私钥`）与 UTF-8 片段截断（`SecurityPolicy`/`load_cli_config`） |
| `apps/coop_tools_cli/tests/cli_tests.cpp` | 策略、MCP stdio JSON-RPC 与离线分帧单测 |

### 2.8 scripts/ 与 resources/

| 路径 | 职责 |
|---|---|
| `scripts/build_gpui.ps1` | 按锁文件构建 GPUI Release，检查静态 CRT 和 PE 元数据 |
| `scripts/capture_opus_review_pack.py` | 核验发行指纹，在隔离桌面采集真实界面截图，并记录场景与缺失项 |
| `scripts/env_msvc.ps1` | 探测本机 vcvars64、vcpkg 与项目内 MSVC Rust 工具链；将 TEMP/TMP/CARGO_TARGET_DIR/CARGO_HOME/RUSTUP_HOME/VCPKG_* 锁入工作区内；仅影响当前进程环境 |
| `scripts/gates/verify_architecture.py` | 静态门禁：层间反向/兄弟/私有 include、文件 >1400 行、6 行契约头注释、文本伪图标、写死宽度按钮、socket bind/listen、高频 SetTimer、旧品牌残留、CODEBASE_MAP 失步/过期路径 |
| `resources/i18n/languages.manifest.json` 和 `resources/i18n/locales/` | 16 语种词典与语言元数据 |
| `resources/i18n/verify.py`、`resources/i18n/README.md` | 独立检查各语言键集和格式占位符；词典说明 |
| `scripts/gates/update_codebase_map.py` | 复用门禁遍历范围，刷新 2.9 和 4.2 的标记区。新增文件若使用另一种契约头，需补解析或显式描述。 |

### 2.9 全仓目录与逐文件索引

使用架构门禁的 `walk`，包含资源、许可和锁文件，排除工作日志目录、构建缓存、链接等。线程列来自文件头 `Thread` 或 `Thread Affinity`，职责来自 `Purpose` 或 `Role`。入口优先采用 `Entry`，D2D 缺省入口和窗口手势域以文件名标注的入口由脚本补充。静态资源无执行线程。索引反映源码声明，运行时所有权见第 3 节。

<!-- BEGIN FILES -->

共 1004 个文件、107 个子目录。路径从仓库根起算。

#### 仓库根目录

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `.gitattributes` |  文件 | — | — |
| `.gitignore` | 版本控制排除项 | — | — |
| `CMakeLists.txt` | configure Co-op Tools for x64 MSVC and Rust. | `scripts/build_release.ps1 drives the Release build in .build/integrated` | build time only. |
| `CODEBASE_MAP.md` | 架构、文件与命令索引 | — | — |
| `Cargo.lock` | 本工作区 Rust 依赖版本锁 | — | — |
| `Cargo.toml` | native content library workspace. | `cargo build -p rust_content` | build time only. |
| `LICENSE` | GPL v3 许可正文 | — | — |
| `LICENSE-EXCEPTION.md` | Windows 链接例外 | — | — |
| `NOTICE.md` | 来源及依赖许可说明 | — | — |
| `OCR_MODELS.md` | .md 文件 | — | — |
| `README.md` | 目录使用说明 | — | — |
| `THIRD_PARTY_NOTICES.txt` | .txt 文件 | — | — |
| `ocr-models.sha256` | .sha256 文件 | — | — |
| `vcpkg.json` | 原生依赖基线与可选特性 | — | — |
| `使用说明.txt` | .txt 文件 | — | — |

#### `.cargo`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `.cargo/config.toml` | Windows x64 Rust 静态 CRT 编译策略 | `target.x86_64-pc-windows-msvc.rustflags` | Cargo 构建机 |

#### `apps`

下级目录包括 `coop_tools_cli`、`coop_tools_host`、`coop_tools_search_svc`。

#### `apps/coop_tools_cli`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `apps/coop_tools_cli/CMakeLists.txt` | Build coop-tools-cli.exe and read-only MCP/policy tests | `coop-tools-cli` | Build time only |
| `apps/coop_tools_cli/cli.manifest` | Windows 应用清单 | — | — |
| `apps/coop_tools_cli/cli.rc` | Windows 资源脚本 | — | — |

#### `apps/coop_tools_cli/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `apps/coop_tools_cli/src/cli_json.cpp` | Zero-dependency JSON DOM for coop-tools-cli and stdio MCP server | `coop::cli::Json::dump, parse_json` | Caller confined |
| `apps/coop_tools_cli/src/cli_json.h` | Zero-dependency JSON DOM for coop-tools-cli and stdio MCP server | `coop::cli::Json, parse_json` | Caller confined |
| `apps/coop_tools_cli/src/main.cpp` | coop-tools-cli.exe entry (search, content, status, mcp, todo, pack) | `wmain` | Main thread (synchronous CLI / stdio MCP loop) |
| `apps/coop_tools_cli/src/mcp.cpp` | Read-only stdio JSON-RPC 2.0 MCP server (NDJSON & Content-Length) | `run_mcp_stdio, run_mcp_loop, handle_rpc_message` | Single stdio loop thread |
| `apps/coop_tools_cli/src/mcp.h` | Read-only stdio JSON-RPC 2.0 MCP server (NDJSON & Content-Length) | `coop::cli::run_mcp_stdio, run_mcp_loop, handle_rpc_message` | Single stdio loop thread |
| `apps/coop_tools_cli/src/pipe_client.cpp` | SID-protected local named pipe client for CoopTools.Search.v1 | `WinPipeSearchBackend::is_pipe_available, exchange` | Caller confined |
| `apps/coop_tools_cli/src/pipe_client.h` | SID-protected local named pipe client for CoopTools.Search.v1 | `SearchBackend, WinPipeSearchBackend` | Caller confined |
| `apps/coop_tools_cli/src/policy.cpp` | Zero-trust CLI/MCP security policy and UTF-8 snippet truncation | `SecurityPolicy, load_cli_config` | Caller confined |
| `apps/coop_tools_cli/src/policy.h` | Zero-trust CLI/MCP security policy and UTF-8 snippet truncation | `SecurityPolicy, LoadedCliConfig, load_cli_config` | Caller confined |

#### `apps/coop_tools_cli/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `apps/coop_tools_cli/tests/cli_tests.cpp` | Unit tests for CLI SecurityPolicy, MCP stdio JSON-RPC, and offline framing | `main` | Main test thread |
| `apps/coop_tools_cli/tests/manual_cli.py` | Exercise the actual CLI, WAL and manual offline pack flow | `py -3 -B manual_cli.py <cli executable> <sandbox parent>` | Single synchronous child process per action |

#### `apps/coop_tools_host`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `apps/coop_tools_host/CMakeLists.txt` | Windows tray host and its isolated acceptance harness | `CoopTools` | Build only |
| `apps/coop_tools_host/host.h` | Local host services and UI thread handoff | `Kernel, Shell, Hotkeys` | UI except pipe workers |
| `apps/coop_tools_host/host.manifest` | Windows 应用清单 | — | — |
| `apps/coop_tools_host/host.rc` | Windows 资源脚本 | — | — |
| `apps/coop_tools_host/hotkey_diag.cpp` | Bounded diagnostic queue with a fixed, payload-free record format | `HotkeyDiag::mark` | A single worker writes records outside the producer lock |
| `apps/coop_tools_host/hotkey_diag.h` | Portable-only structured timing for hotkey routing | `HotkeyDiag lifetime around Desktop` | UI and event-pipe producers, one file writer |
| `apps/coop_tools_host/hotkey_tests.cpp` | Offline hotkey policy and diagnostic privacy regression tests | `coop_host_hotkey_tests` | Test thread and diagnostic writer only |
| `apps/coop_tools_host/hotkeys.cpp` | Global shortcuts, fallback and foreground yielding | `Hotkeys::install and refresh` | UI pump, no allocations or module calls inside keyboard callbacks |
| `apps/coop_tools_host/idle.h` | Coalesce transient window closures and bound retained IPC storage | `Desktop pump and Kernel::run` | Deadline on UI, buffer on pipe worker after UI handoff |
| `apps/coop_tools_host/idle_tests.cpp` | Verify one-shot cleanup and request storage after UI handoff | `main` | Test thread and worker, no desktop access |
| `apps/coop_tools_host/ipc.cpp` | SID-restricted kernel requests and GPUI events | `Kernel::dispatch, Shell::show` | Worker I/O and process management, UI command dispatch |
| `apps/coop_tools_host/launch.cpp` | Resolve portable storage and start fixed companion applications | `locations, start, register_apps` | UI |
| `apps/coop_tools_host/main.cpp` | Single-instance desktop host, tray and lifecycle routing | `wWinMain` | UI STA owns the pump and CommandBus |
| `apps/coop_tools_host/settings.cpp` | Event-driven settings reload and atomic effective key publication | `SettingsWatch, setting_bytes, publish_shortcuts` | UI pump waits directly on the overlapped directory event |
| `apps/coop_tools_host/tests.cpp` | Portable multi-process host acceptance with disposable peers | `coop_host_tests, also copied as GPUI and viewer fixtures` | Test main, synchronous pipe client under CTest timeout |

#### `apps/coop_tools_search_svc`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `apps/coop_tools_search_svc/CMakeLists.txt` | Build optional per-user search process | `CoopTools_SearchService` | configure |
| `apps/coop_tools_search_svc/main.cpp` | On-demand per-user process, no SCM or installation | `wmain` | Worker-Pool |
| `apps/coop_tools_search_svc/searchservice.manifest` | Windows 应用清单 | — | — |
| `apps/coop_tools_search_svc/searchservice.rc` | Windows 资源脚本 | — | — |

#### `assets`

下级目录包括 `brand`、`icons`、`illustrations`。

#### `assets/brand`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `assets/brand/coop.ico` | 应用图标 | — | — |
| `assets/brand/coop.svg` | 品牌矢量图 | — | — |
| `assets/brand/coop_blue.svg` | 品牌矢量图 | — | — |
| `assets/brand/coop_mark.svg` | 品牌矢量图 | — | — |

#### `assets/icons`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `assets/icons/act-arrow.svg` | SVG · action / ActArrow | — | — |
| `assets/icons/act-blur.svg` | SVG · action / ActBlur | — | — |
| `assets/icons/act-check.svg` | SVG · action / ActCheck | — | — |
| `assets/icons/act-chevron-right.svg` | SVG · action / ActChevronRight | — | — |
| `assets/icons/act-close.svg` | SVG · action / ActClose | — | — |
| `assets/icons/act-copy.svg` | SVG · action / ActCopy | — | — |
| `assets/icons/act-ellipse.svg` | SVG · action / ActEllipse | — | — |
| `assets/icons/act-eraser.svg` | SVG · action / ActEraser | — | — |
| `assets/icons/act-highlight.svg` | SVG · action / ActHighlight | — | — |
| `assets/icons/act-inpaint.svg` | SVG · action / ActInpaint | — | — |
| `assets/icons/act-line.svg` | SVG · action / ActLine | — | — |
| `assets/icons/act-mic-mute.svg` | SVG · action / ActMicMute | — | — |
| `assets/icons/act-mosaic.svg` | SVG · action / ActMosaic | — | — |
| `assets/icons/act-number.svg` | SVG · action / ActNumber | — | — |
| `assets/icons/act-pen.svg` | SVG · action / ActPen | — | — |
| `assets/icons/act-rect.svg` | SVG · action / ActRect | — | — |
| `assets/icons/act-redo.svg` | SVG · action / ActRedo | — | — |
| `assets/icons/act-save.svg` | SVG · action / ActSave | — | — |
| `assets/icons/act-text.svg` | SVG · action / ActText | — | — |
| `assets/icons/act-theme-moon.svg` | SVG · action / ActThemeMoon | — | — |
| `assets/icons/act-theme-sun.svg` | SVG · action / ActThemeSun | — | — |
| `assets/icons/act-undo.svg` | SVG · action / ActUndo | — | — |
| `assets/icons/brand-coop.svg` | SVG · brand / BrandCoop | — | — |
| `assets/icons/manifest.json` | 图标分类、枚举和几何统计 | — | — |
| `assets/icons/nav-capture.svg` | SVG · nav / NavCapture | — | — |
| `assets/icons/nav-devtools.svg` | SVG · nav / NavDevtools | — | — |
| `assets/icons/nav-home.svg` | SVG · nav / NavHome | — | — |
| `assets/icons/nav-input.svg` | SVG · nav / NavInput | — | — |
| `assets/icons/nav-search.svg` | SVG · nav / NavSearch | — | — |
| `assets/icons/nav-settings.svg` | SVG · nav / NavSettings | — | — |
| `assets/icons/nav-window.svg` | SVG · nav / NavWindow | — | — |
| `assets/icons/tool-alt-tab.svg` | SVG · tool / ToolAltTab | — | — |
| `assets/icons/tool-annotation.svg` | SVG · tool / ToolAnnotation | — | — |
| `assets/icons/tool-audio-switch.svg` | SVG · tool / ToolAudioSwitch | — | — |
| `assets/icons/tool-auto-zoom.svg` | SVG · tool / ToolAutoZoom | — | — |
| `assets/icons/tool-awake-dimmer.svg` | SVG · tool / ToolAwakeDimmer | — | — |
| `assets/icons/tool-beauty-shell.svg` | SVG · tool / ToolBeautyShell | — | — |
| `assets/icons/tool-bookmarks.svg` | SVG · tool / ToolBookmarks | — | — |
| `assets/icons/tool-calculator.svg` | SVG · tool / ToolCalculator | — | — |
| `assets/icons/tool-clean-paste.svg` | SVG · tool / ToolCleanPaste | — | — |
| `assets/icons/tool-cli-mcp.svg` | SVG · tool / ToolCliMcp | — | — |
| `assets/icons/tool-clipboard.svg` | SVG · tool / ToolClipboard | — | — |
| `assets/icons/tool-color-picker.svg` | SVG · tool / ToolColorPicker | — | — |
| `assets/icons/tool-command-palette.svg` | SVG · tool / ToolCommandPalette | — | — |
| `assets/icons/tool-content-search.svg` | SVG · tool / ToolContentSearch | — | — |
| `assets/icons/tool-file-dialog.svg` | SVG · tool / ToolFileDialog | — | — |
| `assets/icons/tool-key-remap.svg` | SVG · tool / ToolKeyRemap | — | — |
| `assets/icons/tool-keycast.svg` | SVG · tool / ToolKeycast | — | — |
| `assets/icons/tool-locksmith.svg` | SVG · tool / ToolLocksmith | — | — |
| `assets/icons/tool-lua-automation.svg` | SVG · tool / ToolLuaAutomation | — | — |
| `assets/icons/tool-map.json` | 工具键到 SVG 名称的映射 | — | — |
| `assets/icons/tool-mouse-gesture.svg` | SVG · tool / ToolMouseGesture | — | — |
| `assets/icons/tool-ocr.svg` | SVG · tool / ToolOcr | — | — |
| `assets/icons/tool-omni-search.svg` | SVG · tool / ToolOmniSearch | — | — |
| `assets/icons/tool-paste-queue.svg` | SVG · tool / ToolPasteQueue | — | — |
| `assets/icons/tool-photo-viewer.svg` | SVG · tool / ToolPhotoViewer | — | — |
| `assets/icons/tool-phrase.svg` | SVG · tool / ToolPhrase | — | — |
| `assets/icons/tool-pin-groups.svg` | SVG · tool / ToolPinGroups | — | — |
| `assets/icons/tool-pin.svg` | SVG · tool / ToolPin | — | — |
| `assets/icons/tool-port-killer.svg` | SVG · tool / ToolPortKiller | — | — |
| `assets/icons/tool-quick-look.svg` | SVG · tool / ToolQuickLook | — | — |
| `assets/icons/tool-record-studio.svg` | SVG · tool / ToolRecordStudio | — | — |
| `assets/icons/tool-scroll-capture.svg` | SVG · tool / ToolScrollCapture | — | — |
| `assets/icons/tool-snap-zones.svg` | SVG · tool / ToolSnapZones | — | — |
| `assets/icons/tool-snip.svg` | SVG · tool / ToolSnip | — | — |
| `assets/icons/tool-spotlight.svg` | SVG · tool / ToolSpotlight | — | — |
| `assets/icons/tool-sync.svg` | SVG · tool / ToolSync | — | — |
| `assets/icons/tool-table-extract.svg` | SVG · tool / ToolTableExtract | — | — |
| `assets/icons/tool-todo.svg` | SVG · tool / ToolTodo | — | — |
| `assets/icons/tool-translate.svg` | SVG · tool / ToolTranslate | — | — |
| `assets/icons/tool-watermark.svg` | SVG · tool / ToolWatermark | — | — |
| `assets/icons/tool-workspaces.svg` | SVG · tool / ToolWorkspaces | — | — |

#### `assets/illustrations`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `assets/illustrations/color_picker.svg` | 品牌矢量图 | — | — |
| `assets/illustrations/file_search.svg` | 品牌矢量图 | — | — |
| `assets/illustrations/ocr.svg` | 品牌矢量图 | — | — |
| `assets/illustrations/snip.svg` | 品牌矢量图 | — | — |

#### `crates`

下级目录包括 `rust_content`。

#### `crates/rust_content`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `crates/rust_content/Cargo.toml` | SIMD search kernel | `cargo build -p rust_content` | Build |

#### `crates/rust_content/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `crates/rust_content/src/constants.rs` | constants | `scan limits` | worker, no shared mutable document state |
| `crates/rust_content/src/encoding.rs` | encoding | `detect_encoding_slice` | worker, no shared mutable document state |
| `crates/rust_content/src/ffi.rs` | ffi | `coop_rs_scan_mapped_text` | worker, no shared mutable document state |
| `crates/rust_content/src/lib.rs` | lib | `coop_rs_* exports` | worker, no shared mutable document state |
| `crates/rust_content/src/matcher.rs` | matcher | `RustMultiTermMatcher` | worker, no shared mutable document state |
| `crates/rust_content/src/regex.rs` | Thompson UTF-16 NFA | `LinearUtf16Regex` | worker, no shared mutable document state |
| `crates/rust_content/src/regression.rs` | Mapped text and UTF-16 regression tests | `cargo test -p rust_content` | Test workers |
| `crates/rust_content/src/simd.rs` | simd | `find_byte_simd / find_exact_bytes_simd` | worker, no shared mutable document state |
| `crates/rust_content/src/snippet.rs` | snippet | `build_aligned_snippet` | worker, no shared mutable document state |

#### `include`

下级目录包括 `coop`。

#### `include/coop`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `include/coop/KernelIpc.h` | GPUI local command wire format and C adapter | `coop_dispatch_frame_v1` | UI thread for dispatch, any for frame inspection |
| `include/coop/KernelIpc.hpp` | Borrowed IPC views and bounded frame codec | `DecodeCommand, EncodeCommand` | Any |
| `include/coop/PhysicalInput.h` | one-use Kernel.v1 input tickets on a supervised desktop. | `attach, arm, keyboard, mouse` | one pipe worker and independent low-level hook threads |
| `include/coop/PluginSdk.h` | Module lifecycle and synchronous commands | `CommandBus::Register, Dispatch` | UI thread |
| `include/coop/RustContentKernel.h` | Pure C ABI | `coop_rs_*` | worker, no shared mutable document state |
| `include/coop/SettingsSchema.h` | Config schema v1 and immutable UI metadata | `coop_settings_v1, coop::FindSetting` | Any |
| `include/coop/ToolId.h` | Stable atomic capability IDs | `ToolId, kTools, FindTool` | Any |

#### `libs`

下级目录包括 `foundation`、`platform_win`、`plugin_sdk`、`ui_d2d`。

#### `libs/foundation`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/foundation/CMakeLists.txt` | configure foundation. | `parent CMakeLists.txt` | build time only. |

#### `libs/foundation/include`

下级目录包括 `coop`。

#### `libs/foundation/include/coop`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/foundation/include/coop/SingleFlightGate.h` | Hold exclusive ownership across asynchronous startup and teardown | `SingleFlightGate::try_open` | Concurrent admission, one owner per lease |
| `libs/foundation/include/coop/foundation.h` | Core storage, results and Windows diagnostics | `coop::foundation` | Caller confined except queues and diagnostics |

#### `libs/foundation/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/foundation/src/foundation.cpp` | Normalize paths, sample process resources, capture local crash artifacts | `CrashCapture::install, probe, long_path` | Single installer, exclusive DbgHelp calls |

#### `libs/foundation/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/foundation/tests/foundation_tests.cpp` | Exercise storage, FIFO, contention and dump output | `main` | Main plus joined producers and consumers |

#### `libs/platform_win`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/platform_win/CMakeLists.txt` | configure platform_win. | `parent CMakeLists.txt` | build time only. |

#### `libs/platform_win/include`

下级目录包括 `coop`。

#### `libs/platform_win/include/coop`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/platform_win/include/coop/platform_win.h` | Composition, event-driven frame pacing, low-level input, local IPC | `coop::platform_win` | UI for composition, installing pump for hooks, worker for VSync |

#### `libs/platform_win/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/platform_win/src/paste_detail.h` | Validate editor selections and dispatch paste chords. | `ReadSelection, SendChord` | Input caller, outside the hook callback. |
| `libs/platform_win/src/platform_win.cpp` | Windows composition and low-latency system interfaces | `CompositionHost::render, HookBus::publish, create_user_pipe` | See platform_win.h |

#### `libs/platform_win/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/platform_win/tests/platform_win_tests.cpp` | Exercise IPC security, frame pacing, input and DComp | `main` | Main and clock worker |

#### `libs/plugin_sdk`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/plugin_sdk/CMakeLists.txt` | Native plugin API and protocol | `coop_plugin_sdk` | Build time |
| `libs/plugin_sdk/CommandBus.cpp` | Synchronous dispatch and safe lifecycle transitions | `CommandBus` | UI thread |
| `libs/plugin_sdk/ContentAbiTests.c` | Verify Rust static archive through C declarations | `main` | One worker |
| `libs/plugin_sdk/KernelIpc.cpp` | Length checked little-endian IPC framing | `coop_dispatch_frame_v1` | Caller thread, dispatch on UI |
| `libs/plugin_sdk/KernelTests.cpp` | Release-safe SDK invariant checks | `main` | Single-threaded |
| `libs/plugin_sdk/SettingsSchema.cpp` | Settings metadata, 341 migrated rows followed by extensions | `SettingsSchema, coop_settings_v1` | Any |
| `libs/plugin_sdk/gpui_ipc.rs` | Local GPUI client codec for kernel protocol v1 | `encode and decode_ack` | Any, dispatch on UI thread |

#### `libs/ui_d2d`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/ui_d2d/CMakeLists.txt` | D2D 视觉库与测试 | `coop_ui_d2d` | 构建期 |

#### `libs/ui_d2d/include`

下级目录包括 `coop`。

#### `libs/ui_d2d/include/coop`

下级目录包括 `ui_d2d`。

#### `libs/ui_d2d/include/coop/ui_d2d`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/ui_d2d/include/coop/ui_d2d/Acrylic.h` | Acrylic glass material, Win11/Win10 backdrop, theme sync, controls, Toast HUD, confirm dialog, and HUD i18n. | `coop::ui_d2d::ApplyWindowAcrylic, AcrylicSurface, AcrylicToastHud, ShowAcrylicConfirm, PublishAppearance` | Token, i18n, AppearanceHub, and ToastHud calls are thread-safe; D2D/HWND rendering is UI-Thread affine. |
| `libs/ui_d2d/include/coop/ui_d2d/DynamicPillLayout.h` | DirectWrite single-line nowrap dynamic text + shortcut keycap pill measurement and rendering. | `MeasureDynamicPill` | UI-Thread (DirectWrite / Direct2D resource usage). |
| `libs/ui_d2d/include/coop/ui_d2d/HudAvoidanceEngine.h` | Multi-monitor mixed-DPI HUD placement and obstacle/cursor/taskbar avoidance solver. | `HudAvoidanceEngine::ComputePlacement` | Pure solver is thread-safe/stateless; EnumerateSystemMonitors safe on UI-Thread. |
| `libs/ui_d2d/include/coop/ui_d2d/IconRegistry.h` | Compile-time registry of 70 pure-geometry 24x24 SVG path icons and 32 kernel tool-key mappings. | `FindIconByToolKey / GetIconDescriptor` | Pure immutable static tables; lock-free read on any thread. |
| `libs/ui_d2d/include/coop/ui_d2d/NoiseBrush.h` | Procedural 64x64 paper-grain noise texture generator and D2D wrapping ID2D1BitmapBrush cache. | `GeneratePaperNoise64x64 / PaperNoiseBrush` | GeneratePaperNoise64x64 is thread-safe; PaperNoiseBrush is UI-Thread affine. |
| `libs/ui_d2d/include/coop/ui_d2d/SvgPathGeometry.h` | SVG 1.1 path parser to ID2D1PathGeometry and device-independent geometry cache renderer. | `ParseSvgPathToD2D / SvgIconCache` | UI-Thread (Direct2D factory / render target affinity). |
| `libs/ui_d2d/include/coop/ui_d2d/ThemeTokens.h` | Orthogonal Clay/Blue x Light/Dark/System theme tokens, radii, typography, and noise specs. | `GetThemeTokens` | Pure immutable value types; safe to read on any thread. |

#### `libs/ui_d2d/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/ui_d2d/src/AcrylicBackdrop.cpp` | Win11 DWM/DirectComposition acrylic backdrop, Win10 translucent fallback, and AcrylicSurface renderer. | `ApplyWindowAcrylic, AcrylicSurface::Initialize, AcrylicSurface::BeginDraw, AcrylicSurface::EndDraw` | UI-Thread affine for HWND, D3D11, D2D1.1, DirectComposition, and GDI resources. |
| `libs/ui_d2d/src/AcrylicConfirmDialog.cpp` | Self-drawn acrylic default-cancel confirmation dialog replacing all system MessageBox prompts. | `AcrylicConfirmState, MeasureConfirmDialog, DrawConfirmDialog, ShowAcrylicConfirm` | AcrylicConfirmState is pure state; Measure/Draw/ShowAcrylicConfirm are UI-Thread affine. |
| `libs/ui_d2d/src/AcrylicControls.cpp` | Acrylic panel, 1px separator, Ghost SVG icon button with 12x2.5 bar, and external Tooltip window. | `DrawAcrylicPanel, DrawAcrylicSeparator, DrawGhostIconButton, ComputeExternalTooltipLayout, AcrylicTooltipWindow` | UI-Thread affine for Direct2D/DirectWrite drawing and tooltip HWND management. |
| `libs/ui_d2d/src/AcrylicThemeSync.cpp` | Acrylic material tokens, appearance.txt I/O, live AppearanceHub, and ReadDirectoryChangesW watcher. | `GetAcrylicMaterial, PublishAppearance, SubscribeAppearance, AppearanceFileWatcher::Start` | All hub/parser/token APIs are thread-safe; AppearanceFileWatcher owns an overlapped I/O thread. |
| `libs/ui_d2d/src/AcrylicToastHud.cpp` | Thread-safe no-focus AcrylicToastHud with on-demand fade-out and up to two lines. | `AcrylicToastHud, GlobalToastHud, ShowGlobalToast, MeasureToastCapsule, DrawToastCapsule` | Show/ShowKey/Hide/state getters are thread-safe; HWND/D2D runs on bound UI or dedicated GetMessage thread. |
| `libs/ui_d2d/src/DynamicPillLayout.cpp` | Implements DirectWrite nowrap dynamic pill layout measurement and Direct2D rendering. | `MeasureDynamicPill` | UI-Thread (DirectWrite / Direct2D). |
| `libs/ui_d2d/src/HudAvoidanceEngine.cpp` | Implements multi-monitor mixed-DPI HUD placement and collision avoidance solver. | `HudAvoidanceEngine::ComputePlacement, HudAvoidanceEngine::EnumerateSystemMonitors` | ComputePlacement is pure/thread-safe; EnumerateSystemMonitors UI-Thread safe. |
| `libs/ui_d2d/src/HudI18n.cpp` | 16-language HUD mini-glossary JSON loader and compiled zh/en fallback lookup. | `ResolveHudText, FormatHudText, SetHudI18nDirectory, NormalizeHudLanguageCode` | Thread-safe via mutex-protected cache and immutable fallback tables. |
| `libs/ui_d2d/src/IconData.inc` | 编译期 SVG 路径数据，由 gen_icons.py 生成 | — | — |
| `libs/ui_d2d/src/IconRegistry.cpp` | Implements lookup and enumeration over the 70 compiled SVG path icons and 32 kernel tool keys. | `FindIconByToolKey / GetIconDescriptor` | Pure immutable static tables; safe on any thread. |
| `libs/ui_d2d/src/NoiseBrush.cpp` | Procedural 64x64 paper-grain noise tile generator and wrapping ID2D1BitmapBrush cache. | `GeneratePaperNoise64x64 / PaperNoiseBrush` | Generator is stateless/thread-safe; PaperNoiseBrush is UI-Thread affine. |
| `libs/ui_d2d/src/SvgPathGeometry.cpp` | Full SVG 1.1 path parser into ID2D1PathGeometry and cached vector icon/brand renderer. | `ParseSvgPathToD2D / SvgIconCache` | UI-Thread (ID2D1Factory / ID2D1RenderTarget). |
| `libs/ui_d2d/src/ThemeTokens.cpp` | Exact static definitions of Clay/Blue x Light/Dark theme token palettes per design.md. | `GetThemeTokens` | Pure immutable static data; lock-free read on any thread. |

#### `libs/ui_d2d/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/ui_d2d/tests/test_acrylic.cpp` | Real pixel and interactive C++20 tests for Acrylic backdrop, Win10 fallback, theme sync, controls, Tooltip, Toast HUD, Confirm dialog, and 16-lang HUD i18n. | `main (CTest target coop_ui_d2d_acrylic_tests)` | STA main thread with isolated background threads for cross-thread Toast, file watcher, and modal keystroke tests. |
| `libs/ui_d2d/tests/test_ui_d2d.cpp` | End-to-end C++20 verification of ThemeTokens, 70 SVG D2D icons, 32 tool-key mappings, DynamicPill, NoiseBrush, and HudAvoidance. | `main` | Single-threaded STA test harness using headless WIC D2D render target. |

#### `libs/ui_d2d/tools`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `libs/ui_d2d/tools/gen_icons.py` | Single-source-of-truth generator for 70 pure-path 24x24 SVG icons, manifest.json, tool-map.json, and IconData.inc. | `py -3 -B libs/ui_d2d/tools/gen_icons.py [--root PATH]` | Single-threaded build-time script; deterministic UTF-8 output. |

#### `modules`

下级目录包括 `capture_pin`、`capture_scroll`、`capture_snip`、`capture_studio`、`clipboard_input`、`dev_inspector`、`file_dialog`、`ocr_translate`、`present_assist`、`search_omni`、`todo_sync`、`window_gesture`。

#### `modules/capture_pin`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/capture_pin/CMakeLists.txt` | Build capture pin. | `coop_capture_pin` | Build time. |
| `modules/capture_pin/register.h` | Register capture pin commands. | `coop::capture_pin::Register` | Host UI. |

#### `modules/capture_pin/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/capture_pin/src/Hover.h` | No-activate pin actions and numbered colour palette. | `Hover::open, pinAction` | Host UI. |
| `modules/capture_pin/src/Image.cpp` | WIC animation composition and lossless cold slots adapted from PinGifDecoder and PinMemoryGovernor. | `Image` | Host UI. |
| `modules/capture_pin/src/Image.h` | Pin surfaces, GIF timing and cold storage. | `Image::load, cool and warm` | Host UI. |
| `modules/capture_pin/src/Pin.cpp` | F3 clipboard pins, ghost recovery, group filters and bounded close history. | `Register` | Host UI. |
| `modules/capture_pin/src/Window.h` | Layered BGRA rendering, anchored eight-way resize and 120 Hz wheel easing. | `PinWindow` | Host UI, wake-only timer worker. |

#### `modules/capture_pin/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/capture_pin/tests/Tests.cpp` | Portable pin regression suite. | `main` | Test UI. |

#### `modules/capture_scroll`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/capture_scroll/CMakeLists.txt` | Build capture scroll. | `coop_capture_scroll` | Build time. |
| `modules/capture_scroll/register.h` | Register capture scroll commands. | `coop::capture_scroll::Register` | Host UI. |

#### `modules/capture_scroll/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/capture_scroll/src/Hybrid.h` | Adaptive wheel pacing and manual takeover for hybrid scroll capture. | `Hybrid::observe` | Capture worker. |
| `modules/capture_scroll/src/Match.cpp` | Multi-band consensus and active-row verification adapted from upstream ScrollCapture. | `match` | Capture worker. |
| `modules/capture_scroll/src/Scroll.cpp` | Hybrid capture controller, screen selection and CommandBus delivery. | `Register` | Host UI and single capture worker. |
| `modules/capture_scroll/src/Stitch.cpp` | Spill and stream top-down BMP output without rebuilding a full canvas. | `Stitch::append and save` | Capture worker. |
| `modules/capture_scroll/src/Stitch.h` | Bounded BGRA scroll capture and disk staging. | `Stitch::append, Stitch::save` | Single capture worker. |
| `modules/capture_scroll/src/Toolbar.h` | Measured scroll actions, status and pointer feedback. | `Toolbar::layout, Toolbar::paint` | Host UI. |

#### `modules/capture_scroll/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/capture_scroll/tests/Tests.cpp` | Portable scroll regression suite. | `main` | Test UI. |

#### `modules/capture_snip`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/capture_snip/CMakeLists.txt` | Screenshot module and portable tests | `coop_capture_snip` | build |
| `modules/capture_snip/register.h` | Screenshot module registration | `coop::capture_snip::Register` | UI thread |

#### `modules/capture_snip/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/capture_snip/src/Backend.cpp` | Multi-adapter desktop duplication and per-monitor fallback | `captureDesktop` | capture worker |
| `modules/capture_snip/src/Backend.h` | Per-output D3D11 readback and HDR conversion | `captureDesktop` | capture worker |
| `modules/capture_snip/src/BeautyShell.cpp` | Palette bloom, SDF silhouette, contact shadow and adaptive window chrome | `applyBeautyShell` | UI thread |
| `modules/capture_snip/src/BeautyShell.h` | Adapted from upstream capture/BeautyShell.h and BeautyShell.cpp | `resolveBeautyPaletteRgb` | UI thread |
| `modules/capture_snip/src/BeautyStore.cpp` | Validate and persist screenshot backgrounds in a portable library | `BeautyStore::list, importFile, remove` | caller's COM apartment, serialized mutations |
| `modules/capture_snip/src/BeautyStore.h` | Portable screenshot style library and lazy image loading | `BeautyStore` | caller's COM apartment, serialized library writes |
| `modules/capture_snip/src/CaptureTrace.cpp` | Append timing records only in an opted-in portable installation | `CaptureTrace::begin, CaptureTrace::log` | UI and capture workers |
| `modules/capture_snip/src/CaptureTrace.h` | Opt-in capture timing without image, geometry or payload data | `CaptureTrace::begin` | UI and capture workers |
| `modules/capture_snip/src/Effects.cpp` | Selection-local reconstruction, magnification and filters | `effect` | UI thread |
| `modules/capture_snip/src/Export.cpp` | WIC file formats and clipboard images from one immutable preview | `exportImage` | UI thread, bounded event waits for OCR transfers |
| `modules/capture_snip/src/Export.h` | PNG encoding and user-directed output | `encodePng` | UI thread, event-driven OCR waiter |
| `modules/capture_snip/src/GlyphSource.cpp` | Asynchronous local recognition of the selected text line | `readOriginal` | UI and Windows OCR callback |
| `modules/capture_snip/src/GlyphSource.h` | Selection-only OCR hint for glyph matching | `readOriginal` | UI and Windows OCR callback |
| `modules/capture_snip/src/Hdr.cpp` | Adapted from upstream capture/CaptureBackend.cpp | `toneMapScRgbFp16RowToBgra8` | capture worker |
| `modules/capture_snip/src/Hud.cpp` | DirectWrite keycaps, SVG controls and render-target recovery | `Hud::paint` | UI thread |
| `modules/capture_snip/src/Hud.h` | DPI-aware toolbar and device-dependent surfaces | `Hud::paint` | UI thread |
| `modules/capture_snip/src/Image.h` | Owned BGRA surfaces and half-open physical rectangles | `Image` | UI thread |
| `modules/capture_snip/src/Markup.cpp` | Vector rasterizer, stroke splitting and 50-step history | `render, Document::apply` | UI thread |
| `modules/capture_snip/src/Markup.h` | Vector document with bounded, branching history | `Document` | UI thread |
| `modules/capture_snip/src/MarkupCurveGeometry.h` | Adapted from upstream capture/MarkupCurveGeometry.h | `sampleCentripetalCatmullRom` | UI thread |
| `modules/capture_snip/src/MarkupInpaintPipeline.cpp` | Robust ring analysis, clean planes and feathered Telea pyramid | `analyzeInpaintBackground` | UI and refinement worker |
| `modules/capture_snip/src/MarkupInpaintPipeline.h` | Scene classification and multiscale inpainting | `renderFastPyramidTelea` | UI and refinement worker |
| `modules/capture_snip/src/Overlay.cpp` | Physical-pixel selection, DWM snapping, editing and async capture | `Overlay::open` | UI thread |
| `modules/capture_snip/src/Overlay.h` | One cancellable overlay shared by tool IDs 7 and 8 | `Overlay::open` | UI thread |
| `modules/capture_snip/src/Refiner.cpp` | Local MI-GAN WinML refinement with owned DirectML device and CPU retry | `Refiner::lookup` | UI and single background worker |
| `modules/capture_snip/src/Refiner.h` | Optional local model and event-driven refinement | `Refiner` | UI and single background worker |
| `modules/capture_snip/src/Register.cpp` | Transactional CommandBus registration and lifetime | `Register` | UI thread |
| `modules/capture_snip/src/Selection.h` | Hit-test and resize a frozen screen selection. | `handles, gripAt, adjust` | UI thread, pure geometry. |
| `modules/capture_snip/src/SnipColor.h` | Fixed colour conversions for inpainting and glyph analysis | `convertSnipColor` | UI and refinement worker |
| `modules/capture_snip/src/TextBackground.cpp` | Robust plane fit and connected-component neighbor protection | `fitRobustLinearBgPlane` | UI thread |
| `modules/capture_snip/src/TextBackground.h` | Neighbor glyph protection and fitted background | `buildNeighborGlyphGuard` | UI thread |
| `modules/capture_snip/src/TextReplaceEngine.cpp` | DirectWrite glyph probing, style estimation and in-place text rendering | `TextReplaceEngine::renderReplacement` | UI thread |
| `modules/capture_snip/src/TextReplaceEngine.h` | Glyph metrics and replacement parameters | `TextReplaceEngine` | UI thread |

#### `modules/capture_snip/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/capture_snip/tests/DesktopStress.h` | Measure frame validity and native resource use on opt-in desktop captures. | `run, warp, idleRelease` | Diagnostic process, synchronous harness. |
| `modules/capture_snip/tests/HudCases.h` | Snip HUD placement regressions on a supplied synthetic render target | `checkHudCases` | UI thread or offline COM STA |
| `modules/capture_snip/tests/RepairTests.cpp` | Synthetic inpainting, style and resource regressions | `main` | UI thread |
| `modules/capture_snip/tests/SnipTests.cpp` | Portable regression tests with private image and hidden overlay | `main` | UI thread |
| `modules/capture_snip/tests/StorageTests.cpp` | Exercise BGRA lifetime with synthetic data and a hidden replay window | `main` | UI and synthetic capture worker |
| `modules/capture_snip/tests/TransferTests.cpp` | Verify screenshot file ownership using only synthetic PNGs. | `main` | MTA test thread and transfer waiters |

#### `modules/capture_studio`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/capture_studio/CMakeLists.txt` | Capture Studio and isolated media tests | `coop_capture_studio` | Build time |
| `modules/capture_studio/register.h` | Register Recorder and AutoZoom | `coop::capture_studio::Register` | Host UI |

#### `modules/capture_studio/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/capture_studio/src/Files.h` | Local subtitle and export path selection in the studio surface. | `Files::open, enter, key, draw` | Host UI. |
| `modules/capture_studio/src/desktop.h` | Region readback from the DXGI output owning the capture rectangle | `Desktop::open, read, reset` | Recording worker |
| `modules/capture_studio/src/direct.cpp` | Timed, explicit desktop recording without a studio window | `wmain` | Console main thread |
| `modules/capture_studio/src/media.cpp` | FFmpeg H.264 capture cache, random access and synchronized export | `Recording, Renderer, exportClip` | One owner at a time, cancellable worker |
| `modules/capture_studio/src/media.h` | Private capture and edit pipeline | `Recording, recordMonitor, render, exportClip` | Exclusive access transferred at worker completion |
| `modules/capture_studio/src/record.cpp` | Explicit monitor capture with WASAPI audio on a shared QPC clock | `recordMonitor` | Recording worker, COM MTA |
| `modules/capture_studio/src/session.h` | Inject a private recording provider for end-to-end sandbox tests | `registerSession` | UI creates the session, worker invokes provider |
| `modules/capture_studio/src/studio.cpp` | Dynamic recorder HUD, background staging, preview worker, and 4-layer editor controller | `Register, registerSession, Studio::summon` | Host UI thread; capture, preview, staging, and export workers post completion to UI |
| `modules/capture_studio/src/studio_border.cpp` | Persistent exterior 4-strip hollow capture border overlay for Setup, Countdown and Recording | `CaptureBorderOverlay::sync, CaptureBorderOverlay::destroy` | UI thread only (Win32 HWND, D2D, DirectWrite) |
| `modules/capture_studio/src/studio_border.h` | Persistent exterior 4-strip hollow capture border overlay for Setup, Countdown and Recording | `CaptureBorderOverlay::sync, CaptureBorderOverlay::destroy` | UI thread only (Win32 HWND, D2D, DirectWrite) |
| `modules/capture_studio/src/studio_clock.h` | Atomic playback clock, persistent coalesced preview worker, and D2D cache | `FrameClock, PreviewWorker, D2DResourceCache` | FrameClock/PreviewWorker synchronize UI and worker threads; D2DResourceCache is UI-thread affine |
| `modules/capture_studio/src/studio_editor.h` | Single-column 3-tier full-frame editor layout, input, and Direct2D rendering | `editorResetSession, editorRebuildControls, editorSyncWindowSize, editorPaint` | Host UI thread only |
| `modules/capture_studio/src/studio_editor_input.cpp` | 3-tier editor WM_NCHITTEST, Z-order mouse/popover input, shortcuts, IME, and cursors | `editorHandleMouse, editorHandleKey, editorHandleIme, editorHandleCursor` | Host UI thread only |
| `modules/capture_studio/src/studio_editor_layout.cpp` | Single-column 3-tier editor layout, 0px-jitter sizing, popovers, and clipboard actions | `editorResetSession, editorRebuildControls, editorSyncWindowSize, editorCopyOutputFile` | Host UI thread only |
| `modules/capture_studio/src/studio_editor_paint.cpp` | Direct2D rendering for 3-tier full-frame editor, filmstrip, popovers, and zoom subtrack | `editorPaint` | Host UI thread only |
| `modules/capture_studio/src/studio_i18n.h` | 16-language UI string dictionary and error formatter for Capture Studio | `currentStudioLang, tr, errorText` | Any (pure immutable static table; reads thread-safe CurrentAppearance) |
| `modules/capture_studio/src/studio_selection.cpp` | Multi-monitor layered region selector with DWM window pick and 8-handle adjustment | `RegionSelector::open, RegionSelector::destroy` | UI thread only (Win32 HWND, D2D, DirectWrite) |
| `modules/capture_studio/src/studio_selection.h` | Multi-monitor layered region selector with DWM window pick and 8-handle adjustment | `RegionSelector::open, RegionSelector::destroy` | UI thread only (Win32 HWND, D2D, DirectWrite) |
| `modules/capture_studio/src/studio_state.h` | Shared private StudioState, enums, button model, and undo stack | `StudioState, Action, Stage, DrawerTab, EditorDrag, Button` | Host UI thread (worker threads touch only atomic/synchronized members) |
| `modules/capture_studio/src/timeline.cpp` | Port StudioTimeline camera dynamics and waveform profile | `Camera::advance, waveform, project, parseSrt` | Single editor or worker |
| `modules/capture_studio/src/timeline.h` | Frame-accurate edits, subtitles and camera tracks | `Edit, Camera, parseSrt` | Single editor or export worker |

#### `modules/capture_studio/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/capture_studio/tests/bus.cpp` | Host frame dispatch, registration rollback and toolbar lifetime | `main` | UI test process, no recording |
| `modules/capture_studio/tests/export.cpp` | Synthetic A/V capture, edit and round-trip tests | `main` | Test process only |
| `modules/capture_studio/tests/hidden.cpp` | Render the production workspace against a generated clip, without showing any window. | `coop_studio_hidden` | Test UI and production preview/export workers. |
| `modules/capture_studio/tests/memory.h` | Process-local DXGI video memory measurement | `videoMemory` | Test main thread |
| `modules/capture_studio/tests/regression.cpp` | Studio zero-jitter layout, shortcuts, overwrite, preview export and border regression tests | `main` | Single UI test thread plus Studio preview and export workers |
| `modules/capture_studio/tests/timeline.cpp` | Deterministic camera, waveform and caption regression checks | `main` | Single test thread |

#### `modules/clipboard_input`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/clipboard_input/CMakeLists.txt` | build the clipboard and phrase domain | `coop_clipboard_input` | build time |
| `modules/clipboard_input/register.h` | register clipboard and text expander together | `coop::clipboard_input::Register` | host UI |

#### `modules/clipboard_input/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/clipboard_input/src/core.h` | private storage, typed requests and ordered paste state | `Store, Object, Queue` | one connection per UI or worker thread |
| `modules/clipboard_input/src/editor.cpp` | Route the editor to GPUI and preserve nonvisual macro test commands. | `ShowPhrases, Editor::open` | Host STA |
| `modules/clipboard_input/src/editor.h` | GPUI phrase launcher and a nonvisual adapter for legacy command tests. | `ShowPhrases, Editor::open` | Host STA |
| `modules/clipboard_input/src/expander.cpp` | Validate a phrase target and replace the matched trigger in one input batch | `Expander::apply, expand` | host STA outside low-level hook callbacks |
| `modules/clipboard_input/src/matcher.h` | CJK suffix matching and single-pass macro expansion | `TextExpanderMatcher` | one owning event thread per matcher |
| `modules/clipboard_input/src/module.cpp` | CommandBus adapters, private reply pipes and clipboard listener | `Register` | host UI pump, cancellable worker per in-flight reply |
| `modules/clipboard_input/src/native.cpp` | format gates, focus-preserving delivery and native OLE drag | `capture, deliver` | STA with a Windows message pump |
| `modules/clipboard_input/src/native.h` | clipboard privacy and foreground control ownership | `capture, deliver, Expander` | UI STA, out-of-context WinEvents |
| `modules/clipboard_input/src/observer.cpp` | Translate physical keys only after foreground privacy checks | `Expander::configure, changed, stop` | low-level callbacks and posted work share the host pump |
| `modules/clipboard_input/src/png.h` | Decode a bounded PNG into Win32 clipboard bitmap representations | `PngBitmaps` | STA caller before opening the clipboard |
| `modules/clipboard_input/src/store.cpp` | crash-atomic clip eviction, cursor queries and phrase persistence | `Store` | dedicated connections for history, UI and each background reader |
| `modules/clipboard_input/src/summarizer.cpp` | bounded CF_HTML, RTF and DROPFILES display extraction | `summarizeText, summarizeFiles, listPreview` | worker-local, no clipboard, shell or file access |
| `modules/clipboard_input/src/summarizer.h` | extract display data without changing clipboard payloads | `summarizeText, summarizeFiles` | history and reply workers, no shared parser state |
| `modules/clipboard_input/src/thumb_wic.cpp` | validate clipboard image headers and encode scaled PNGs in memory | `PreviewImage, pngDimensions, encodeBase64` | MTA, within an ImageSlot |
| `modules/clipboard_input/src/thumb_wic.h` | worker apartment and bounded memory-only image previews | `WorkerApartment, ImageSlot, PreviewImage` | MTA workers share two decode slots |
| `modules/clipboard_input/src/transient.cpp` | Guard a temporary clipboard by sequence number and private nonce | `TemporaryPaste::begin, TemporaryPaste::restore` | UI thread, no sleeping in hook callbacks |
| `modules/clipboard_input/src/transient.h` | Preserve native clipboard data during a private phrase paste | `ClipboardBackup, TemporaryPaste` | host message pump, restore from one-shot notification or stop |

#### `modules/clipboard_input/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/clipboard_input/tests/restore.cpp` | Exercise temporary paste recovery under extended clipboard contention | `coop_clipboard_restore_tests` | test message pump and production thread pool timer |
| `modules/clipboard_input/tests/run.cmake` | never share test history with another execution | `CTest` | test runner |
| `modules/clipboard_input/tests/tests.cpp` | isolated portable acceptance and crash recovery probes | `wmain launched by run.cmake` | STA probe, MTA image writer, reply workers and isolated crash child |

#### `modules/dev_inspector`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/dev_inspector/CMakeLists.txt` | Build inspector and sandbox checks | `coop_dev_inspector` | Build time |
| `modules/dev_inspector/register.h` | Register all four inspector tools | `coop::dev_inspector::Register` | UI thread |

#### `modules/dev_inspector/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/dev_inspector/src/actions.h` | Testable power lifetime and transactional audio updates | `expired, applyEndpoints` | UI owns state. Thread pool callbacks only post tagged messages. |
| `modules/dev_inspector/src/audio.cpp` | CoreAudio switching, microphone capsule and foreground-only plain paste | `audio, copyText` | UI thread |
| `modules/dev_inspector/src/awake.cpp` | Process or timer bound power request and excluded soft night overlay | `awake` | UI thread |
| `modules/dev_inspector/src/clean.cpp` | Bounded plain text transforms without shell, file or network access | `clean` | Any, stateless |
| `modules/dev_inspector/src/color.cpp` | sRGB to OKLCH, HSL and WCAG contrast with DXGI magnification | `picker` | UI paints, thread pool opens DXGI and waits for frames. |
| `modules/dev_inspector/src/color.h` | Color readout, DXGI frame work and desktop rotation | `colorText, FrameWork, contrast, sourcePoint` | UI owns lifecycle, pool callback signals frame completion |
| `modules/dev_inspector/src/feedback.h` | Localized inspector feedback and shared confirmation labels | `toast, local` | UI thread |
| `modules/dev_inspector/src/hud.cpp` | Theme, monitor placement and device loss handling | `Hud::message` | UI thread |
| `modules/dev_inspector/src/hud.h` | Shared DPI-aware transient D2D surfaces | `Hud` | UI thread |
| `modules/dev_inspector/src/internal.h` | Shared Windows primitives and private module factories | `Module` | UI thread |
| `modules/dev_inspector/src/module.cpp` | Atomic registration and rollback | `Register` | UI thread |
| `modules/dev_inspector/src/picker_diag.h` | protected picker presentation on a supervised offline fixture | `PickerDiag::begin, publish, reset` | picker UI, one bounded local pipe message per armed invocation |
| `modules/dev_inspector/src/process.cpp` | IPv4/v6 owner tables, local selection and handle-bound confirmation | `processes` | Worker snapshots, UI selection, confirmation and final checks |
| `modules/dev_inspector/src/process.h` | Fail closed identity checks for selected processes | `identify, authorized, protectedName` | Background snapshots and UI revalidation |
| `modules/dev_inspector/src/window.h` | RAII message routing for transient top level windows | `Window::create` | UI thread |

#### `modules/dev_inspector/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/dev_inspector/tests/clean.h` | Pure transformation regression suite | `checkClean` | UI thread |
| `modules/dev_inspector/tests/picker_diag.cpp` | offline picker diagnostic authorization and paint result regression | `coop_picker_diag_tests` | optional private non-input desktop worker for synthetic D2D |
| `modules/dev_inspector/tests/tests.cpp` | Portable sandbox for native command dispatch, color and process guards | `wmain` | UI thread |

#### `modules/file_dialog`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/file_dialog/CMakeLists.txt` | Build file_dialog module (DialogJump, FileLocksmith, RemoteMaster) and sandbox tests | `coop_file_dialog` | Build time only |
| `modules/file_dialog/register.h` | Register file_dialog domain tools (DialogJump, FileLocksmith) with CommandBus | `coop::file_dialog::Register` | UI thread |

#### `modules/file_dialog/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/file_dialog/src/bounded_probe.h` | Deadline-limited synchronous filesystem queries with bounded slots and I/O cancel | `boundedProbe, boundedProbeEx` | Caller waits only for its deadline, Windows pool owns blocking I/O |
| `modules/file_dialog/src/dialog_navigator.cpp` | Zero-SendInput dialog inspection and navigation with strict transient-close safety | `DialogNavigator` | Managed MTA worker + bounded UNC probe worker (no detached threads) |
| `modules/file_dialog/src/dialog_navigator.h` | Zero-SendInput dialog inspector and safe folder/search navigator with handle validation | `DialogNavigator` | Managed MTA worker (CV-driven, no polling timer, no detached threads) |
| `modules/file_dialog/src/dialog_policy.cpp` | Implementation of dialog classification, layout, search-safety and token guards | `coop::file_dialog::detail policy helpers` | Any (pure functions; comdlg32 MUI cached once) |
| `modules/file_dialog/src/dialog_policy.h` | Pure dialog classification, layout, search-safety and handle-guard policies | `classifyDialogArchitecture, classifyDialogMode, selectBestNonStandardEditCandidate` | Any (pure stateless functions and value structs) |
| `modules/file_dialog/src/dialog_ribbon.cpp` | Acrylic Ghost-icon floating ribbon for file_dialog (4 themes, favorites, reverse jump) | `DialogRibbonOverlay` | UI thread only (zero WM_TIMER polling) |
| `modules/file_dialog/src/dialog_ribbon.h` | Acrylic Ghost-icon dialog ribbon with favorites bar, reverse jump, and live theme sync | `DialogRibbonOverlay` | UI thread only (zero WM_TIMER polling) |
| `modules/file_dialog/src/explorer_tracker.cpp` | On-demand Explorer & third-party file manager path tracker (zero WM_TIMER) | `ExplorerTracker` | STA worker sleeping on condition_variable when idle |
| `modules/file_dialog/src/explorer_tracker.h` | On-demand file manager tracker (Explorer + third-party managers) with LRU priority | `ExplorerTracker` | Managed STA worker sleeps on CV when idle (0% CPU, zero WM_TIMER) |
| `modules/file_dialog/src/file_locksmith.cpp` | Zero-resident dual-engine File Locksmith scanner and M-08 protected unlocker | `FileLocksmithEngine` | Caller / bounded thread pool queries (no resident polling) |
| `modules/file_dialog/src/file_locksmith.h` | Zero-resident dual-engine file lock scanner and verified safe unlocker | `FileLocksmithEngine` | Worker / UI on demand; no background timers or resident hooks |
| `modules/file_dialog/src/lock_i18n.h` | Localized Lock labels | `LockText` | UI thread only |
| `modules/file_dialog/src/lock_window.cpp` | Modeless, cancellable File Locksmith results and actions | `LockWindow::show` | UI owns controls and decisions, pool performs read-only scans |
| `modules/file_dialog/src/lock_window.h` | On-demand results and local confirmation for File Locksmith | `LockWindow::show` | UI thread, immutable scan requests run on the Windows pool |
| `modules/file_dialog/src/module.cpp` | CommandBus integration for file_dialog domain (DialogJump=4, FileLocksmith=27) | `coop::file_dialog::Register` | UI thread |
| `modules/file_dialog/src/path_memory.cpp` | PathMemoryManager implementation with isolated portable/sandbox persistence | `PathMemoryManager` | Thread-safe (internal mutex) |
| `modules/file_dialog/src/path_memory.h` | Per-app dialog path memory, pinned workspace, MRU, favorites, blacklist and sandbox I/O | `PathMemoryManager` | Thread-safe (internal mutex) |
| `modules/file_dialog/src/remote_master.cpp` | Remote desktop anti-stuck-modifier engine, IME sanitizer and hotkey tunnel | `RemoteMasterEngine` | Atomics safe for hook path; UI/caller thread for IME/reconcile |
| `modules/file_dialog/src/remote_master.h` | Remote desktop anti-stuck-modifier engine, hotkey tunnel and IME sanitizer | `RemoteMasterEngine` | UI / Hook-safe atomics; zero background WM_TIMER polling |

#### `modules/file_dialog/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/file_dialog/tests/file_dialog_tests.cpp` | Automated sandbox assertions for file_dialog (DialogJump, FileLocksmith, RemoteMaster) | `main` | Main thread |

#### `modules/ocr_translate`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/ocr_translate/CMakeLists.txt` | Compile on-demand OCR and translation | `coop_ocr_translate` | Build time |
| `modules/ocr_translate/register.h` | Register OCR and translation commands and expose workspace launcher bridge | `coop::ocr_translate::Register` | UI-Thread |

#### `modules/ocr_translate/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/ocr_translate/src/clipboard.cpp` | Publish one table as Excel HTML and Unicode Markdown or TSV | `OcrTableGrid::copyToClipboard` | Worker-Pool |
| `modules/ocr_translate/src/clipboard.h` | Win32 clipboard publication boundary for rollback and format tests | `publishTable` | Worker-Pool |
| `modules/ocr_translate/src/core.h` | Image and text values shared by OCR, layout and translation | `recognize, paint` | Worker-Pool |
| `modules/ocr_translate/src/desktop.cpp` | Drag a physical desktop region without blocking the host message loop | `Desktop::select, Desktop::procedure` | UI-Thread |
| `modules/ocr_translate/src/desktop.h` | Host-thread region selection and completed screenshot handoff | `Desktop::select, Desktop::post` | UI-Thread, worker posts immutable completions |
| `modules/ocr_translate/src/image.cpp` | WIC image I/O and installed Windows OCR languages | `loadImage, saveImage, nativeOcr` | Worker-Pool |
| `modules/ocr_translate/src/layout_rules.h` | Identify OCR spans that must survive image translation unchanged | `protectedText` | Worker-Pool |
| `modules/ocr_translate/src/models.inc` | Pinned RapidOCR v3.10.0 artifact identities | `ModelSpec array` | Worker-Pool |
| `modules/ocr_translate/src/ocr.cpp` | PP-OCRv6 detection, direction and multilingual CTC using Windows ML | `recognize` | Worker-Pool |
| `modules/ocr_translate/src/paint.cpp` | Repair glyph masks and redraw translated text at source resolution | `paint` | Worker-Pool |
| `modules/ocr_translate/src/register.cpp` | CommandBus jobs, workspace bridge, local result handoff and async prewarm | `Register, SetWorkspaceLauncher` | UI-Thread dispatch, Worker-Pool inference and translation |
| `modules/ocr_translate/src/result_json.h` | Build UTF-8 job results without per-block WinRT objects | `ResultJson` | Worker-Pool |
| `modules/ocr_translate/src/table.cpp` | Reconstruct sparse grids from spatial OCR tokens | `OcrTableReconstructor::reconstruct` | Worker-Pool |
| `modules/ocr_translate/src/table.h` | Grid and UTF-8 table formats | `OcrTableGrid` | Worker-Pool |
| `modules/ocr_translate/src/translate.cpp` | Bounded concurrent translation with fail-closed network access | `compare` | Worker-Pool |
| `modules/ocr_translate/src/translate.h` | Translation routing and injectable HTTPS boundary | `compare` | Worker-Pool |

#### `modules/ocr_translate/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/ocr_translate/tests/http_cancel.h` | Verify cancellation of a synchronous HTTPS request without sending data. | `coop::ocr_http_probe::cancellation` | A helper requests cancellation while the sender owns all WinHTTP handles. |
| `modules/ocr_translate/tests/test.cpp` | Portable synthetic screenshots and assertions | `wmain` | Test MTA |

#### `modules/present_assist`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/present_assist/CMakeLists.txt` | Build present_assist module (Spotlight 2.2x zoom & PPT-safe Keycast) and tests | `coop_present_assist` | Build time only |
| `modules/present_assist/register.h` | Register present_assist domain tools (Spotlight, Keycast) with CommandBus | `coop::present_assist::Register` | UI thread |

#### `modules/present_assist/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/present_assist/src/fullscreen_zoom.cpp` | Drive the Windows desktop transform and restore identity on every session exit | `FullscreenZoom::run` | Magnification worker, chained unhandled exception filter |
| `modules/present_assist/src/fullscreen_zoom.h` | Native fullscreen magnification session with critically damped cursor tracking | `FullscreenZoom::start, easeOut, stop` | UI manages lifetime, dedicated worker owns the Magnification API |
| `modules/present_assist/src/keycast_core.cpp` | Keycast smart filter, combo tokenizer, password suppression and spring animation | `KeycastEngine` | Caller-synchronized; static helpers thread-safe |
| `modules/present_assist/src/keycast_core.h` | Keycast smart filter, keystroke translator, burst merge and fluid dynamics engine | `KeycastEngine, KeycastSettings` | Caller-synchronized; pure formatting helpers thread-safe |
| `modules/present_assist/src/keycast_overlay.cpp` | PPT-fullscreen-safe D2D Keycast overlay with 4 themes, SVG icons & nowrap pills | `KeycastOverlay` | UI thread owns HWND/D2D; VSyncClock drives frames only while rows exist |
| `modules/present_assist/src/keycast_overlay.h` | PPT-fullscreen-safe Direct2D Keycast overlay (4 themes, SVG icons, nowrap keycaps) | `KeycastOverlay` | UI thread owns HWND/D2D; VSyncClock ticks only while rows are visible |
| `modules/present_assist/src/module.cpp` | CommandBus integration for present_assist domain (Spotlight=16, Keycast=17) | `coop::present_assist::Register` | UI thread |
| `modules/present_assist/src/overlay_surface.h` | Reusable premultiplied BGRA backing for layered presentation windows | `OverlaySurface::ensure` | Owned and resized by the overlay UI thread |
| `modules/present_assist/src/present_theme.h` | Shared 4-combo Clay/Blue x Light/Dark/System theme helpers for present_assist | `parseColorHex, querySystemDark, relativeLuminance, pickContrastText` | Any (pure helpers; registry read-only query) |
| `modules/present_assist/src/presentation_input.h` | Passive, on-demand keyboard and pointer input for presentation overlays | `PresentationInput` | UI message pump, no allocation or rendering in low-level callbacks |
| `modules/present_assist/src/presentation_monitor.h` | Physical desktop geometry and effective monitor scale for presentation | `monitorRectForPoint, monitorScaleForPoint` | UI consumer and magnification worker, never the low-level hooks |
| `modules/present_assist/src/spotlight_core.cpp` | Spotlight state machine, double-Ctrl detector, shake detector & geometry solvers | `DoubleCtrlMachine, ShakeDetector, SpotlightEngine` | Pure math thread-safe; engine caller-synchronized |
| `modules/present_assist/src/spotlight_core.h` | Spotlight & 2.2x interactive zoom state machine, shake detector and geometry math | `SpotlightEngine, SpotlightSettings` | Lock-safe core; pure geometry algorithms thread-safe |
| `modules/present_assist/src/spotlight_overlay.cpp` | Spotlight & 2.2x interactive zoom D2D overlay with dynamic Magnification API | `SpotlightOverlay` | UI thread owns HWND/D2D; VSyncClock posts ticks only while active |
| `modules/present_assist/src/spotlight_overlay.h` | D2D Spotlight & 2.2x real-time interactive magnification overlay (zero WM_TIMER) | `SpotlightOverlay` | UI thread owns HWND/D2D; VSyncClock drives animation frames on demand only |

#### `modules/present_assist/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/present_assist/tests/keycast_sandbox.h` | Capture Keycast draw calls and replay low-level input without displaying a window | `keycast_sandbox` | Test message pump |
| `modules/present_assist/tests/present_assist_tests.cpp` | Automated sandbox assertions for present_assist (Spotlight 2.2x zoom & Keycast) | `main` | Main thread |

#### `modules/search_omni`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/search_omni/CMakeLists.txt` | Build search providers | `coop_search_omni` | configure |
| `modules/search_omni/register.h` | Register file, content, launcher and preview commands | `coop::search_omni::Register` | UI, asynchronous work on private workers |

#### `modules/search_omni/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/search_omni/src/PinyinEngine.cpp` | Search expression and pinyin matching (PinyinEngine.cpp) | `SearchExpression / PinyinEngine` | Worker-Pool |
| `modules/search_omni/src/PinyinEngine.h` | Search expression and pinyin matching (PinyinEngine.h) | `SearchExpression / PinyinEngine` | Worker-Pool |
| `modules/search_omni/src/SearchExpression.cpp` | Search expression and pinyin matching (SearchExpression.cpp) | `SearchExpression / PinyinEngine` | Worker-Pool |
| `modules/search_omni/src/SearchExpression.h` | Search expression and pinyin matching (SearchExpression.h) | `SearchExpression / PinyinEngine` | Worker-Pool |
| `modules/search_omni/src/SearchPathPrefixCoalescer.h` | Search expression and pinyin matching (SearchPathPrefixCoalescer.h) | `SearchExpression / PinyinEngine` | Worker-Pool |
| `modules/search_omni/src/SearchRequestLimits.h` | Search expression and pinyin matching (SearchRequestLimits.h) | `SearchExpression / PinyinEngine` | Worker-Pool |
| `modules/search_omni/src/UnicodePinyinData.h` | Search expression and pinyin matching (UnicodePinyinData.h) | `SearchExpression / PinyinEngine` | Worker-Pool |
| `modules/search_omni/src/commands.inc` | Display-only command IDs, titles and search aliases | `commands` | Worker-Pool |
| `modules/search_omni/src/content.cpp` | Guard file handles before scanning with the Rust content ABI | `scan, checkedFile` | Worker-Pool |
| `modules/search_omni/src/content_terms.h` | Prepare search terms for native and Rust content matching. | `ContentTerms, scan` | Query worker, synchronous ABI calls. |
| `modules/search_omni/src/engine.cpp` | Validate and execute bounded read-only requests | `Engine::run` | Worker-Pool |
| `modules/search_omni/src/expression_match.inc` | Search expression and pinyin matching (expression_match.inc) | `SearchExpression / PinyinEngine` | Worker-Pool |
| `modules/search_omni/src/expression_plan.inc` | Search expression and pinyin matching (expression_plan.inc) | `SearchExpression / PinyinEngine` | Worker-Pool |
| `modules/search_omni/src/fixed_index.cpp` | Read fixed disks incrementally with ordinary user permissions | `FixedIndex::run` | preindex worker and up to four enumeration workers |
| `modules/search_omni/src/fixed_index.h` | Incremental user-mode index for fixed drives | `FixedIndex::run` | one coordinator, bounded scanners, concurrent readers |
| `modules/search_omni/src/ipc.cpp` | Bounded overlapped local exchanges | `Broker::start` | Worker-Pool |
| `modules/search_omni/src/journal_pool.h` | Lossless FRN, attribute and filename storage for USN snapshots | `JournalPool::append, JournalPool::read` | Worker-Pool, guarded by the owning drive's lock |
| `modules/search_omni/src/launcher.cpp` | Offline browser catalog, system command aliases and arithmetic | `launch, bookmarks` | Worker-Pool |
| `modules/search_omni/src/mft.cpp` | Enumerate NTFS FRNs and maintain names from journal deltas | `Journal::apply, Volumes::Drive::watch` | Worker-Pool |
| `modules/search_omni/src/mft.h` | Read-only NTFS journal state | `Volumes::start` | Worker-Pool |
| `modules/search_omni/src/module.cpp` | UI command lifetimes and per-tool latest-request scheduling | `Register` | UI, asynchronous work on private workers |
| `modules/search_omni/src/pdf_text.h` | Extract text from supported PDF command streams. | `pdf::extract` | Search worker, cancellation via Token. |
| `modules/search_omni/src/quicklook.cpp` | Hand local, verified preview paths to the GPUI shell. | `quickLook, SetPreviewLauncher` | Same host STA as CommandBus. |
| `modules/search_omni/src/quicklook.h` | Classify and prepare local file previews. | `imagePreview, directoryPreview, previewText` | Host STA. |
| `modules/search_omni/src/search.h` | Private query and cancellation state | `Engine` | Worker-Pool |
| `modules/search_omni/src/thread_qos.h` | Dynamic EcoQoS helper for background indexing threads | `enableThreadEcoQoS` | Background indexing workers only (never interactive query or priority threads) |
| `modules/search_omni/src/user_index.cpp` | User-mode priority pre-indexing, PATH software discovery and cache eviction | `UserIndex::startPreindex, UserIndex::visit, resolveDefaultRoots` | Worker-Pool |
| `modules/search_omni/src/user_index.h` | User-mode index with priority pre-indexing and change invalidation | `UserIndex::visit, UserIndex::startPreindex` | Worker-Pool |

#### `modules/search_omni/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/search_omni/tests/document.inc` | Tiny self-authored OPC package with one text node | `test fixture` | test |
| `modules/search_omni/tests/fixture.cmake` | Keep markers out of shipped binaries and other tests' executable directories | `coop_search_fixture_tests` | CTest |
| `modules/search_omni/tests/fixture_tests.cpp` | Verify portable isolation through real providers and a private SID pipe | `wmain via fixture.cmake` | test, pre-index and broker workers |
| `modules/search_omni/tests/hu01_tests.cpp` | Isolated HU01 regression checks for user-mode auto-mount and priority pre-index | `main` | Worker-Pool |
| `modules/search_omni/tests/journal_recovery.cpp` | Synthetic USN recovery, multi-name identity and paging regressions | `coop_journal_recovery` | Worker-Pool |
| `modules/search_omni/tests/providers.h` | Sandbox fixtures for full text and offline favicon queries | `providers` | Worker-Pool |
| `modules/search_omni/tests/records.h` | Journal parser regression fixtures | `records` | Worker-Pool |
| `modules/search_omni/tests/searchbench.cpp` | Measure synthetic USN and portable real-file requests separately | `coop_search_bench` | Worker-Pool |
| `modules/search_omni/tests/searchbench_extra.h` | Compare scoped disk searches and verify optimized journal pages by full sorting | `coop_search_bench --real / --diff` | Worker-Pool |
| `modules/search_omni/tests/tests.cpp` | Isolated search contract checks | `main` | Worker-Pool |

#### `modules/search_omni/tests/isolated`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/search_omni/tests/isolated/CMakeLists.txt` | Isolated Release test graph using prebuilt Rust ABI | `cmake -S modules/search_omni/tests/isolated -B .build/m01/check -G Ninja` | configure |

#### `modules/todo_sync`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/todo_sync/CMakeLists.txt` | Build todo_sync static library and offline tests | `coop_todo_sync` | Build time only |
| `modules/todo_sync/register.h` | Register TodoSync domain with CommandBus and expose local JSON dispatch | `coop::todo_sync::Register / DispatchLocalJson` | UI thread |

#### `modules/todo_sync/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/todo_sync/src/crypto.cpp` | Windows CNG (BCrypt) AES-256-GCM, PBKDF2, SHA-256, HMAC, and DPAPI helpers | `coop::todo_sync::crypto` | Thread-safe (stateless system crypto calls) |
| `modules/todo_sync/src/crypto.h` | Windows CNG (BCrypt) AES-256-GCM, PBKDF2, SHA-256, HMAC, and DPAPI helpers | `coop::todo_sync::crypto` | Thread-safe (stateless system crypto calls) |
| `modules/todo_sync/src/json.cpp` | Zero-dependency RFC 8259 JSON DOM and canonical serializer | `Json::dump, parse_json` | Caller confined |
| `modules/todo_sync/src/json.h` | Zero-dependency RFC 8259 JSON DOM and canonical serializer | `Json, parse_json` | Caller confined |
| `modules/todo_sync/src/manual_sync.cpp` | User-initiated HTTPS WebDAV, S3 SigV4 and local folder pack transfer | `ManualPackSync` | Blocking CLI invocation, never on UI or MCP dispatch |
| `modules/todo_sync/src/manual_sync.h` | One-shot encrypted package transfer boundary | `sync::transfer, sync::prepare_request` | Explicit CLI caller only |
| `modules/todo_sync/src/module.cpp` | CommandBus module adapter for ToolId::TodoSync (28) | `coop::todo_sync::Register` | UI thread (synchronous CommandBus dispatch, offline only) |
| `modules/todo_sync/src/pack_merge.cpp` | Backup schema compat, controlled deep-merge, and API secret portability | `coop::todo_sync::pack` | Caller confined |
| `modules/todo_sync/src/pack_service.cpp` | Offline .ctpack v2 build, verify, inspect, export, import, and folder sync | `coop::todo_sync::pack` | Caller confined |
| `modules/todo_sync/src/pack_service.h` | Offline .ctpack v2 backup, merge-compat, and folder sync service API | `coop::todo_sync::pack` | Caller confined |
| `modules/todo_sync/src/paths.cpp` | Portable/AppData path resolution, safe filenames, and atomic file I/O | `coop::todo_sync::paths` | Caller confined |
| `modules/todo_sync/src/paths.h` | Portable/AppData path resolution, safe filenames, and atomic file I/O | `coop::todo_sync::paths` | Caller confined |
| `modules/todo_sync/src/shortcuts.cpp` | Create, fingerprint and remove portable Windows shell links | `coop::todo_sync::shortcuts::dispatch` | Caller apartment, serialized manifest writers |
| `modules/todo_sync/src/shortcuts.h` | Portable shortcut management for local JSON and IPC | `coop::todo_sync::shortcuts::dispatch` | Synchronous caller, per-data-directory writer lock |
| `modules/todo_sync/src/todo_ops.cpp` | TodoStore CRUD, short-prefix resolution, recurrence, queries, and export | `TodoStore group/list/task/step methods` | Caller confined (cross-process locked by todo.lock) |
| `modules/todo_sync/src/todo_store.cpp` | Todo date helpers, JSON codec, cross-process lock, and WAL engine | `SimpleDate, TodoDatabase, WalRecord, TodoStore::open` | Caller confined (cross-process locked by todo.lock) |
| `modules/todo_sync/src/todo_store.h` | Todo database schema, WAL record model, date helpers, and store API | `TodoStore, TodoDatabase, SimpleDate` | Caller confined (cross-process locked by todo.lock) |

#### `modules/todo_sync/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/todo_sync/tests/manual_sync_tests.cpp` | Synthetic transport contracts and offline path rejection | `run_manual_sync_tests` | Main test thread, no network |
| `modules/todo_sync/tests/pack_tests.cpp` | Unit tests for AES-256-GCM/DPAPI .ctpack v2 export/import/merge/sync | `run_pack_tests` | Main test thread |
| `modules/todo_sync/tests/todo_sync_tests.cpp` | Unit tests for TodoStore WAL, recovery, recurrence, and CommandBus | `main, run_pack_tests` | Main test thread |

#### `modules/window_gesture`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/window_gesture/CMakeLists.txt` | Build gesture library and portable regression suite | `CMakeLists.txt` | Build time |
| `modules/window_gesture/keyguard.manifest` | Windows 应用清单 | — | — |
| `modules/window_gesture/keyguard.rc` | Windows 资源脚本 | — | — |
| `modules/window_gesture/register.h` | Register input and window tools atomically | `coop::window_gesture::Register` | UI-Thread |
| `modules/window_gesture/tests.cpp` | Isolated Win32 regression tests with owned HWND fixtures and brief F23/F24 injection | `wmain` | Test process |

#### `modules/window_gesture/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/window_gesture/src/alt_release.h` | Post a single delayed notification to a gesture window | `GestureWake::arm, consume and cancel` | UI owns state, pool callback only posts a ticket |
| `modules/window_gesture/src/domain.cpp` | Six command endpoints, hook pump and lifecycle | `Register / Domain / Pump` | UI-Thread and dedicated hook pump |
| `modules/window_gesture/src/effects.cpp` | Bounded input injection, monitor DDC and audio sessions | `Injector / brightness / volume` | UI-Thread and brightness worker |
| `modules/window_gesture/src/effects.h` | Track only injected downs and compensate incomplete batches | `Injector / brightness / volume` | UI-Thread |
| `modules/window_gesture/src/gesture_i18n.h` | Localized Gesture labels | `GestureText` | UI thread only |
| `modules/window_gesture/src/guard.cpp` | Start the co-located key guard with an overlapped private pipe | `ExitGuard` | UI-Thread and hook pump |
| `modules/window_gesture/src/guard.h` | Private pipe guard protocol for incomplete modifier batches | `ExitGuard` | UI-Thread and independent exit watcher |
| `modules/window_gesture/src/input.cpp` | Synchronous right and middle gestures, rocker, edge wheel, Caps layer and switch policy | `Filter::feed` | Hook-NoAlloc |
| `modules/window_gesture/src/input.h` | Fixed-size input policy, actions and bounded Lua output | `Filter::feed` | Hook-NoAlloc and UI tests |
| `modules/window_gesture/src/layout.h` | Desktop identities, layout geometry, workspace verification and nonactivating panels | `Workspace / Overlay` | UI-Thread |
| `modules/window_gesture/src/sandbox.cpp` | Per-request Lua state, memory and instruction quotas, transactional action whitelist | `sandbox` | UI-Thread |
| `modules/window_gesture/src/watcher.cpp` | Release all owned keys still pending at parent exit | `wmain` | Independent blocking pipe reader |
| `modules/window_gesture/src/windows.cpp` | Enumerate switchable windows, place and verify layouts, draw selection feedback | `place / Workspace::save` | UI-Thread |

#### `modules/window_gesture/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `modules/window_gesture/tests/alt_release.cpp` | Exercise the real Alt-up wake and cancellation on a private HWND | `wmain, standalone C++20 test linked with user32` | UI message queue and the production threadpool callback |

#### `resources`

下级目录包括 `i18n`。

#### `resources/i18n`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `resources/i18n/README.md` | 目录使用说明 | — | — |
| `resources/i18n/languages.manifest.json` | 语言清单 | — | — |
| `resources/i18n/test_verify.py` | exercise HUD validation with deliberately invalid catalogs and calls. | `py -3 -B resources/i18n/test_verify.py` | single-threaded unittest runner. |
| `resources/i18n/verify.py` | validate bundled translations against the English key set. | `run this script with Python 3 from the workspace` | single-threaded build-time check. |

#### `resources/i18n/hud`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `resources/i18n/hud/ar.json` | .json 文件 | — | — |
| `resources/i18n/hud/de.json` | .json 文件 | — | — |
| `resources/i18n/hud/en.json` | .json 文件 | — | — |
| `resources/i18n/hud/es.json` | .json 文件 | — | — |
| `resources/i18n/hud/fr.json` | .json 文件 | — | — |
| `resources/i18n/hud/id.json` | .json 文件 | — | — |
| `resources/i18n/hud/it.json` | .json 文件 | — | — |
| `resources/i18n/hud/ja.json` | .json 文件 | — | — |
| `resources/i18n/hud/ko.json` | .json 文件 | — | — |
| `resources/i18n/hud/pl.json` | .json 文件 | — | — |
| `resources/i18n/hud/pt-BR.json` | .json 文件 | — | — |
| `resources/i18n/hud/ru.json` | .json 文件 | — | — |
| `resources/i18n/hud/tr.json` | .json 文件 | — | — |
| `resources/i18n/hud/vi.json` | .json 文件 | — | — |
| `resources/i18n/hud/zh-TW.json` | .json 文件 | — | — |
| `resources/i18n/hud/zh.json` | .json 文件 | — | — |

#### `resources/i18n/locales`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `resources/i18n/locales/ar.json` | 本地化词典 | `ar` | — |
| `resources/i18n/locales/de.json` | 本地化词典 | `de` | — |
| `resources/i18n/locales/en.json` | 本地化词典 | `en` | — |
| `resources/i18n/locales/es.json` | 本地化词典 | `es` | — |
| `resources/i18n/locales/fr.json` | 本地化词典 | `fr` | — |
| `resources/i18n/locales/id.json` | 本地化词典 | `id` | — |
| `resources/i18n/locales/it.json` | 本地化词典 | `it` | — |
| `resources/i18n/locales/ja.json` | 本地化词典 | `ja` | — |
| `resources/i18n/locales/ko.json` | 本地化词典 | `ko` | — |
| `resources/i18n/locales/pl.json` | 本地化词典 | `pl` | — |
| `resources/i18n/locales/pt-BR.json` | 本地化词典 | `pt-BR` | — |
| `resources/i18n/locales/ru.json` | 本地化词典 | `ru` | — |
| `resources/i18n/locales/tr.json` | 本地化词典 | `tr` | — |
| `resources/i18n/locales/vi.json` | 本地化词典 | `vi` | — |
| `resources/i18n/locales/zh-TW.json` | 本地化词典 | `zh-TW` | — |
| `resources/i18n/locales/zh.json` | 本地化词典 | `zh` | — |

#### `scripts`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `scripts/build_gpui.ps1` | Build the locked GPUI release with static MSVC CRT and verify its PE metadata. | `powershell -NoProfile -File scripts/build_gpui.ps1` | One Cargo job, single-lane thin LTO. Check commit headroom before starting. |
| `scripts/build_release.ps1` | build the six portable x64 products from one source snapshot. | `powershell -NoProfile -File scripts/build_release.ps1 -PythonExe python.exe` | a single controller owns the shared Ninja tree through publication. |
| `scripts/build_static_deps.ps1` | build the pinned release-only static dependencies for x64 MSVC. | `.\scripts\build_static_deps.ps1 [-PlanOnly] from a developer shell` | one installer per workspace. Do not run alongside manual installs. |
| `scripts/capture_opus_review_pack.py` | capture real, release-bound UI frames on isolated Windows desktops. | `py -3 -B scripts/capture_opus_review_pack.py [--group 1 ...] [--dpi 96\|120]` | serial controller, supervised desktop and isolated child jobs. |
| `scripts/env_msvc.ps1` | import the x64 MSVC and project Rust environment. | `. .\scripts\env_msvc.ps1` | run before spawning any build workers. |
| `scripts/package_release.py` | plan, publish and independently verify the three 0.1.0 release archives. | `py -3 -B scripts/package_release.py --build release --plan` | single controller, no product execution or desktop interaction. |
| `scripts/release_build.py` | bind the six portable executables to one integrated release build. | `python -B scripts/release_build.py --verify` | build_release.ps1 owns the build mutex, verification is read-only. |
| `scripts/run_chaos_soak.py` | Wave 5 ST-01 portable runner and strict JSON release gate | `py -3 -B scripts/run_chaos_soak.py --help` | main thread, job-scoped children |
| `scripts/run_isolated_soak.ps1` | build and run the dedicated ST-01 desktop supervisor | `-SelfTest or explicit -Run` | serial build and one foreground run |
| `scripts/run_ux_capture.ps1` | WU02 disposable UX capture and offline test | `-SelfTest or -Run, explicit candidate and baseline` | serial /MT build and one guarded desktop |

#### `scripts/gates`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `scripts/gates/measure_idle.py` | supplemental 10-second idle and tray check for Windows x64. | `py -3 -B scripts/gates/measure_idle.py --pid N [--pid M ...]` | single observer, no target interaction or global process scan. |
| `scripts/gates/test_package_release.py` | fail-closed tests using tiny locally generated inputs only. | `py -3 -B scripts/gates/test_package_release.py` | sequential unittest runner. |
| `scripts/gates/test_release_build.py` | test source provenance and in-place release upgrades on tiny fixtures. | `python -B scripts/gates/test_release_build.py` | serial unittest runner. |
| `scripts/gates/test_runtime_architecture.py` | prevent development-only dependencies from entering the runtime. | `python -B scripts/gates/test_runtime_architecture.py` | single test runner, no product startup. |
| `scripts/gates/update_codebase_map.py` | refresh the file inventory and command index in CODEBASE_MAP.md. | `py -3 -B scripts/gates/update_codebase_map.py [--check]` | single maintenance worker, deterministic ordering. |
| `scripts/gates/verify_architecture.py` | enforce layer boundaries, source contracts and the repository map. | `py -3 -B scripts/gates/verify_architecture.py [--root PATH]` | single build worker, deterministic traversal. |
| `scripts/gates/verify_pe_imports.py` | Audit the x64 portable tree before packaging. | `py -3 -B scripts/gates/verify_pe_imports.py RELEASE_DIRECTORY` | Single process, sequential read-only inspection. |
| `scripts/gates/verify_ux.py` | Reject legacy native prompts, direct presentation of error codes and stale home badges. | `py -3 -B scripts/gates/verify_ux.py [--self-test]` | Single caller, no UI or IPC. |

#### `scripts/triplets`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `scripts/triplets/x64-windows-static.cmake` | x64 Release 静态库与静态 CRT | — | — |

#### `tests`

下级目录包括 `auxiliary_windows`、`host_lifecycle`、`native_stress`、`ocr_workbench`、`physical_e2e`、`portable_startup`、`stability_soak`、`ux_capture`。

#### `tests/auxiliary_windows`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `tests/auxiliary_windows/CMakeLists.txt` | Register standalone Windows auxiliary-window regression tests. | `Configure with AUX_CANDIDATE and AUX_BASELINE paths relative to repo root` | Each gate controller owns a separate desktop and Job per case. |
| `tests/auxiliary_windows/pipes.py` | Serve local GPUI event, kernel and search test endpoints. | `Pipes, poll, send` | Controller polls pipes while sampling windows, no detached workers. |
| `tests/auxiliary_windows/sandbox.py` | Confine one verified GPUI shell and inspect its private desktop. | `Session, isolation_state, capture, press, type_query` | Controller owns Win32 state, watchdog only terminates the Job. |
| `tests/auxiliary_windows/themes.py` | capture eight real home views with synthetic data on hidden desktops. | `python -B tests/auxiliary_windows/themes.py` | one launcher per private desktop, serialized for attribution. |
| `tests/auxiliary_windows/verify.py` | Regress real GPUI search-to-QuickLook activation in portable builds. | `py -3 -B tests/auxiliary_windows/verify.py CANDIDATE BASELINE.json` | Main controller pumps local IPC and samples the shell's windows. |

#### `tests/host_lifecycle`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `tests/host_lifecycle/CMakeLists.txt` | isolated product lifecycle tests | `run.ps1` | serial |
| `tests/host_lifecycle/lifecycle.cpp` | real portable host + GPUI lifecycle, adapted from coldverify | `run.ps1 -BuildId release [-Mode cold\|tray\|low]` | single observer, bounded waits, no input synthesis. |
| `tests/host_lifecycle/run.ps1` | test the current release against its frozen manifest | `./tests/host_lifecycle/run.ps1 -BuildId release` | one serial build, one product at a time |

#### `tests/native_stress`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `tests/native_stress/CMakeLists.txt` | build the x64 portable stress driver separately from product binaries. | `cmake -S tests/native_stress -B .build/native_stress -G Ninja` | CMake configuration process. |
| `tests/native_stress/protocol.hpp` | Authenticate the host PID and exchange bounded pipe frames. | `coop_stress_runner --self-test or --run MODE` | controller thread owns each session. |
| `tests/native_stress/runner.cpp` | Dispatch explicitly selected stress workloads and emit evidence. | `coop_stress_runner --self-test or --run MODE` | controller thread owns each session. |
| `tests/native_stress/session.hpp` | Own the job, desktop and portable data for one isolated run. | `coop_stress_runner --self-test or --run MODE` | controller thread owns each session. |
| `tests/native_stress/surfaces.hpp` | Locate product windows and exercise focus transitions. | `coop_stress_runner --self-test or --run MODE` | controller thread owns each session. |
| `tests/native_stress/workloads.hpp` | Drive burst, cross-tool, search and theme workloads. | `coop_stress_runner --self-test or --run MODE` | controller thread owns each session. |

#### `tests/ocr_workbench`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `tests/ocr_workbench/CMakeLists.txt` | register the OCR workbench's offline guard checks. | `standalone CTest project on Windows` | one Python controller. |
| `tests/ocr_workbench/audit.py` | summarize independently captured workbench client pixels. | `py -3 -B tests/ocr_workbench/audit.py RUN_UUID` | serial offline review. |
| `tests/ocr_workbench/ocr_pin.cpp` | Exercise the real Pin window created by an OCR overlay job. | `registerPin and verifyPin in coop_ocr_tests` | the OCR test's UI thread. |
| `tests/ocr_workbench/verify.py` | observe tool 12 in the verified host and production GPUI. | `py -3 -B tests/ocr_workbench/verify.py --hidden-build release` | controller polls only its own Job and renders only the workbench HWND. |

#### `tests/physical_e2e`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `tests/physical_e2e/CMakeLists.txt` | build the opt-in interactive release verifier separately. | `cmake -S tests/physical_e2e -B .build/physical-dev -G Ninja` | single CMake configure step. |
| `tests/physical_e2e/chaos_frame.h` | inspect the rendered GPUI sidebar and Settings controls in client DIPs. | `chaos::Frame::read and tap` | verifier controller. |
| `tests/physical_e2e/chaos_health.h` | verify live job members, responsiveness and endpoint counts. | `chaos::health` | one monitor per controller or observer thread. |
| `tests/physical_e2e/chaos_pages.cpp` | verify theme and locale changes through rendered GPUI controls. | `chaos::pages` | foreground controller. |
| `tests/physical_e2e/checkerboard.h` | compare visible samples and decoded DIB pixels to the fixture. | `screen, decode and capture_self_test` | desktop test controller only. |
| `tests/physical_e2e/clipboard_guard.h` | preserve the original empty clipboard on a dedicated test session. | `snapshot first, adopt while open, restore at exit` | verifier controller, including final cleanup. |
| `tests/physical_e2e/desktop.cpp` | drive the active input desktop and render a known pixel fixture. | `create_target, visible, pump, key, click and chord` | calling GUI thread pumps window messages. |
| `tests/physical_e2e/evidence.cpp` | persist measured values and verify mandatory suite coverage. | `Context::record, publish, self_test` | controller only. |
| `tests/physical_e2e/fingerprint.cpp` | validate six pinned release images against the integrated receipt. | `Session::verify_release` | before process creation. |
| `tests/physical_e2e/handle_port_audit.h` | count per-process ALPC ports, kernel handles and GUI resources. | `handle_sample(host_pid,shell_pid)` | foreground controller only. |
| `tests/physical_e2e/main.cpp` | explicit-consent release acceptance on a dedicated input desktop. | `--self-test or --run --dedicated-empty-test-session` | single STA-compatible controller. |
| `tests/physical_e2e/physical.h` | shared black-box desktop test interface. | `suite_a, suite_b, suite_c, Context::record` | foreground controller owns the message queue. |
| `tests/physical_e2e/prepare.cpp` | establish an exclusive fixture before launching a release tool. | `Session::prepare` | foreground controller. |
| `tests/physical_e2e/release_session.h` | pin a single portable release and its owned data directory. | `Session::prepare, start and stop` | verifier foreground controller. |
| `tests/physical_e2e/session.cpp` | own the verifier's job, host, shell and disposable data lifetime. | `Session::start and stop` | foreground controller. |
| `tests/physical_e2e/suite_b.cpp` | dispatch B01-B15 and validate release pipe traffic. | `suite_b` | foreground controller. |
| `tests/physical_e2e/suite_b.h` | B01-B15 external verification helpers. | `physical::suite_b` | foreground controller, bounded local IPC. |
| `tests/physical_e2e/suite_b_content.cpp` | UTF-8/GBK/PDF fixture and local MCP file-hit verification. | `content, mcp` | foreground controller and one release CLI child. |
| `tests/physical_e2e/suite_b_decode.cpp` | inspect every frame of a locally exported MP4. | `verify_video` | synchronous controller. |
| `tests/physical_e2e/suite_b_dialog.cpp` | exercise the native Save As dialog with DialogJump. | `dialog` | timer callbacks run inside the common dialog modal loop. |
| `tests/physical_e2e/suite_b_ocr.cpp` | offline OCR, clipboard table and image translation evidence. | `ocr, translate` | foreground controller polls the asynchronous result file. |
| `tests/physical_e2e/suite_b_pin.cpp` | validate pin composition, wheel scale and tiling by screen metrics. | `pin, groups` | foreground controller. |
| `tests/physical_e2e/suite_b_png.cpp` | decode real PNGs and serialize synthetic RGB test patterns. | `read_png, save_png` | COM initialized by the suite. |
| `tests/physical_e2e/suite_b_scroll.cpp` | verify automatic scroll and stitched screen output. | `scroll` | foreground controller paints on product wheel input. |
| `tests/physical_e2e/suite_b_search.cpp` | first-hit, launcher and preview evidence. | `file_search, quicklook, launcher` | foreground controller. |
| `tests/physical_e2e/suite_b_snip.cpp` | evaluate marked and undone CF_DIB crops independently. | `snip, annotation` | foreground controller. |
| `tests/physical_e2e/suite_b_video.cpp` | drive real studio setup, bounded capture and MP4 export. | `recorder, zoom` | foreground controller, no background desktop or audio input. |
| `tests/physical_e2e/suite_capture.cpp` | drive one hundred F1 captures and measure host and shell resources. | `physical::suite_a` | foreground controller with bounded message pumping. |
| `tests/physical_e2e/suite_chaos_3000.cpp` | exercise real hotkeys, PID-authenticated search IPC and dismissal. | `suite_c, only via explicitly opted-in verifier` | foreground controller and a high-resolution one-shot timer. |
| `tests/physical_e2e/suite_tail.cpp` | run B16 to B32 independently and preserve negative observations. | `physical::suite_b_tail` | caller owns the GUI queue and apartment. |
| `tests/physical_e2e/suite_tail.h` | shared live evidence helpers for B16 to B32. | `physical::suite_b_tail and the two private child fixtures` | main GUI thread except for processes launched explicitly. |
| `tests/physical_e2e/suite_tail_audio.cpp` | verify product audio effects and restore the original endpoint state. | `audioEvidence, only in a dedicated, interactive verifier run` | verifier STA, no capture streams. |
| `tests/physical_e2e/suite_tail_child.cpp` | launch a release companion or isolated verifier helper. | `Child::start and physical::suite_tail_child` | child has no UI and exits if its parent pipe closes. |
| `tests/physical_e2e/suite_tail_clipboard.cpp` | exercise history paste, expansion, color copy and clean paste. | `history, expand, picker and clean` | verifier GUI thread, each clipboard access under its own lock. |
| `tests/physical_e2e/suite_tail_presentation.cpp` | measure actual zoom, clicked button and keycast suppression. | `spotlight and keycast` | controller GUI thread. |
| `tests/physical_e2e/suite_tail_process.cpp` | prove file unlock and port release using one verifier child per case. | `locksmith and port` | foreground controller, confirmation scoped to its own PID lookup. |
| `tests/physical_e2e/suite_tail_shade.cpp` | verify B31 with an OS execution state and four captured colors. | `shade` | foreground verifier controller. |
| `tests/physical_e2e/suite_tail_todo.cpp` | round-trip a generated task and inspect two portable shortcuts. | `todo` | controller owns COM, child receives a synthetic passphrase via stdin. |
| `tests/physical_e2e/suite_tail_viewer.cpp` | measure PhotoViewer zoom using known color transitions. | `viewer` | controller waits for the viewer render loop. |
| `tests/physical_e2e/suite_tail_windows.cpp` | observe actual input and window geometry for B18, B19, B22 and B23. | `gesture, lua, remap and snap` | release drags from a helper during the modal move loop. |
| `tests/physical_e2e/suite_tail_workspace.cpp` | gate desktop-wide actions to an isolated pair of targets. | `workspace and switcher` | foreground controller. |

#### `tests/portable_startup`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `tests/portable_startup/CMakeLists.txt` | Register portable gate safety tests without starting product code. | `cmake -S tests/portable_startup -B .build/g22/checks -G Ninja` | Serial desktop gate. |
| `tests/portable_startup/isolation.py` | Launch one known image in an atomic single-process Job. | `exclusive(), run_case()` | Serial controller owns desktop, process, Job and output handles. |
| `tests/portable_startup/test_verify.py` | Negative input and isolation tests without launching product code. | `py -3 -B tests/portable_startup/test_verify.py` | Standalone serial unittest process. |
| `tests/portable_startup/verify.py` | Verify six portable PE identities and safely exercise four auxiliary programs. | `py -3 -B tests/portable_startup/verify.py bin/release .build/integrated/baseline-release.json` | Serial execution under the shared desktop test mutex. |

#### `tests/stability_soak`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `tests/stability_soak/CMakeLists.txt` | link only ST-01 to integrated Release libraries | `configure in .build/u4soak/native` | build worker |
| `tests/stability_soak/README.md` | 目录使用说明 | — | — |
| `tests/stability_soak/desktop.py` | complete live ST-01 transitions, sampling and release assertions | `exercise` | main runner plus endpoint sampler |
| `tests/stability_soak/faults.py` | owned target, clipboard ingestion and desktop colour proof | `called before GPUI opens its persistent kernel connection` | runner UI thread and a single loopback child |
| `tests/stability_soak/frames.py` | first composed content evidence and timing gates | `capture, observe and summarize` | input thread, QPC using perf_counter_ns |
| `tests/stability_soak/home_resident.py` | reproduce fast hero reversals and Chromium clipboard bursts | `run(root, seconds)` | guarded interactive test runner |
| `tests/stability_soak/idle_threads.py` | optional ST-01 thread CPU evidence outside the process CPU interval | `snapshot, save` | idle caller only, no polling or background work |
| `tests/stability_soak/input_guard.py` | correlate last-input ticks with runner-tagged low-level input events | `InputGuard around the private interactive payload` | main injector and a hook message pump |
| `tests/stability_soak/picker_present.py` | protected picker presentation upper bound and WU02 canvas witness | `Channel, swatch, audit, audit_canvas` | controller only, no callbacks into the picker |
| `tests/stability_soak/probe.cpp` | production denylist and CompositionHost device recovery | `st01 guard \| device \| focus <owned-home-HWND> <GPUI-PID>` | calling STA |
| `tests/stability_soak/test_frames_picker.py` | replay protected U4 picker frames and a full hotkey sequence | `py -3 -B -I tests/stability_soak/test_frames_picker.py` | serial, no live input or desktop calls |
| `tests/stability_soak/test_gate.py` | reject missing or contradictory ST-01 evidence without desktop activity | `CTest st01_gate` | test runner |
| `tests/stability_soak/test_picker_present.py` | offline negative cases for protected first-submission diagnostics | `unittest discover` | test controller |
| `tests/stability_soak/test_u4.py` | offline U4 ownership, input and evidence regressions | `unittest discover` | single test runner |
| `tests/stability_soak/visual.py` | verify GPUI interactions using owned client pixels | `UI.route, appearance, palette and switches` | interactive runner |
| `tests/stability_soak/win.py` | Win64 process telemetry, owned-window access and kernel frames | `imported by ST-01` | synchronous runner |

#### `tests/stability_soak/runner`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `tests/stability_soak/runner/CMakeLists.txt` | build the standalone ST-01 desktop supervisor | `scripts/run_isolated_soak.ps1` | one build worker |
| `tests/stability_soak/runner/README.md` | 目录使用说明 | — | — |
| `tests/stability_soak/runner/clipboard_receipt.py` | bind locked fixture writes to the original desktop controller | `desktop_runner live payload only, before importing either entry point` | fixture UI thread, while the fixture still holds OpenClipboard |
| `tests/stability_soak/runner/runner.cpp` | supervise ST-01 tray callbacks on Default, all input on a fresh desktop | `scripts/run_isolated_soak.ps1` | supervisor on Default, independent controller on the new desktop |
| `tests/stability_soak/runner/test_receipt.py` | exercise real fixture cleanup against an in-memory station | `py -3 -B -I tests/stability_soak/runner/test_receipt.py` | main unittest process |

#### `tests/stability_soak/runner/public`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `tests/stability_soak/runner/public/clipboard_guard.h` | shared ST-01 and WU02 station clipboard lease | `live controller before any tray, fixture or product process` | controller polls the private pipe and verifies after Job drain |
| `tests/stability_soak/runner/public/desktop_restore.h` | bounded recovery for the two private desktop supervisors | `restoreDesktop after the Job is drained` | controller or independent supervising parent |

#### `tests/ux_capture`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `tests/ux_capture/CMakeLists.txt` | build the standalone WU02 desktop supervisor | `scripts/run_ux_capture.ps1` | one build worker |
| `tests/ux_capture/capture.py` | WU02 private UX capture matrix and audit report | `scripts/run_ux_capture.ps1` | one supervised session, serial themes |
| `tests/ux_capture/fixtures.py` | verify and stage six immutable PEs and synthetic UX inputs | `prepare / validate` | serial before any desktop switch |
| `tests/ux_capture/picker_capture.py` | bind WU02 picker presentation, owned canvas and final copy | `collect inside Channel.arm, audit_matrix for read-only release replay` | serial controller, QPC ticks converted once at injection |
| `tests/ux_capture/runner.cpp` | WU02 private input supervisor, adapted from stability_soak/runner | `scripts/run_ux_capture.ps1` | supervisor on Default, independent controller on the new desktop |
| `tests/ux_capture/screen.py` | private Win32 target, tagged system input, QPC and composed pixels | `Desktop and Guard` | owner pumps messages, separate desktop input observer |
| `tests/ux_capture/session.py` | production host, warm GPUI and native tool scene driver | `Session.run` | serialized actions, OCR completion observer |
| `tests/ux_capture/test_picker_capture.py` | replay WU02 product-canvas and timing evidence offline | `py -3 -B -I tests/ux_capture/test_picker_capture.py` | single, no desktop interaction |
| `tests/ux_capture/test_st19.py` | ST19 synthetic input, focus, pixel and cleanup regressions | `py -3 -B -I tests/ux_capture/test_st19.py` | synchronous, simulated hook and clock delivery |

#### `third_party`

下级目录包括 `notices`。

#### `third_party/notices`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `third_party/notices/0041560f5d419c30e1594567f3b7ac2bc078ff6a68f437e0348ba85d9cf99112.txt` | .txt 文件 | — | — |
| `third_party/notices/01c266bced4a434da0051174d6bee16a4c82cf634e2679b6155d40d75012390f.txt` | .txt 文件 | — | — |
| `third_party/notices/01e1167d54a096d123cf6dfbbeb19587278845c6481d2d66d545669846079551.txt` | .txt 文件 | — | — |
| `third_party/notices/0218327e7a480793ffdd4eb792379a9709e5c135c7ba267f709d6f6d4d70af0a.txt` | .txt 文件 | — | — |
| `third_party/notices/025436edff4cfcdde17a5811fdea78892d8482efd1abdec5a17872d07a4f2112.txt` | .txt 文件 | — | — |
| `third_party/notices/02b80951ce6c1dd25d7278977222a91b2f61a883ca272b0238c52a60a03ae90a.txt` | .txt 文件 | — | — |
| `third_party/notices/02de69b64fc36d9e938f418e52723e42f0b2b226d58a9cb3c8dcbdf7059f5074.txt` | .txt 文件 | — | — |
| `third_party/notices/035e70219855119df4273b3c5b97543ae82e0dd60c520416e759107c602f651b.txt` | .txt 文件 | — | — |
| `third_party/notices/04556ac17ea72a59b51986f9ce00ed6508b714fcdb432e4e76d8bb311c858b69.txt` | .txt 文件 | — | — |
| `third_party/notices/04b60f99a43bfd7fefdc8364b24aac704a2160cef969b75ba6a38b62dc4c4b70.txt` | .txt 文件 | — | — |
| `third_party/notices/04ea4849dba9dcae07113850c6f1b1a69052c625210639914eee352023f750ad.txt` | .txt 文件 | — | — |
| `third_party/notices/050b5ba2c8eb0bd3b996e12ef79312a1c62237f2de1b3c609843f00bb74744f3.txt` | .txt 文件 | — | — |
| `third_party/notices/058f01fe181608d027fcde7e528fc03ea3cf90f30903c407644b0a9bbc54f500.txt` | .txt 文件 | — | — |
| `third_party/notices/0621878e61f0d0fda054bcbe02df75192c28bde1ecc8289cbd86aeba2dd72720.txt` | .txt 文件 | — | — |
| `third_party/notices/07ee94b50a41ee3fc4e13a9b9c60b26fc28488494c465639f7e5f07a3952ec04.txt` | .txt 文件 | — | — |
| `third_party/notices/09ae9a35173439c76fdbc953b5988d815715dc9bdc6191b88e9a393190bb62c4.txt` | .txt 文件 | — | — |
| `third_party/notices/0a54e647fe54104658b5e563c04c6f9edf251710e47bce692e0bd990a4ddaa39.txt` | .txt 文件 | — | — |
| `third_party/notices/0a7701ecfa4e71678c0b4ef49a23a59d204f4d8a6bffee4a67b241bb5cf70363.txt` | .txt 文件 | — | — |
| `third_party/notices/0aab2eeeaa27c8e946c235e5e605c6d52cb0a56d254c660bdcf618d6f7faf4af.txt` | .txt 文件 | — | — |
| `third_party/notices/0ab4d106b6faac07fb6a051815fd1b4d862d730895e2d7d7358c2f13565e7a38.txt` | .txt 文件 | — | — |
| `third_party/notices/0b28172679e0009b655da42797c03fd163a3379d5cfa67ba1f1655e974a2a1a9.txt` | .txt 文件 | — | — |
| `third_party/notices/0b5f24524360e15bcf9fb79bca875f5aa62f01f94f2988e23238c7ec0e6e8784.txt` | .txt 文件 | — | — |
| `third_party/notices/0cec06e0e55fbc3dc5cee4fca9b607f66cb8f4e4dbcf3b3c013594dd156732e9.txt` | .txt 文件 | — | — |
| `third_party/notices/0d25d03b5ab49576178ad0cae7a2648d12c17ad0452fe49c07e55e4b59aa5257.txt` | .txt 文件 | — | — |
| `third_party/notices/0d542e0c8804e39aa7f37eb00da5a762149dc682d7829451287e11b938e94594.txt` | .txt 文件 | — | — |
| `third_party/notices/0f96a83840e146e43c0ec96a22ec1f392e0680e6c1226e6f3ba87e0740af850f.txt` | .txt 文件 | — | — |
| `third_party/notices/10d30a673cd5e9349bdc02aeb48f14b3386d27d0da32df8f0a555d4aa16aa551.txt` | .txt 文件 | — | — |
| `third_party/notices/11a7964ccc0dd115d16720ab1d826c5d03e52838748ffaba3d21bae8bcacd82a.txt` | .txt 文件 | — | — |
| `third_party/notices/123a331b5dbf04c30097fa43b8f858bc85df671fe776de498d01f3d6b7c1f69e.txt` | .txt 文件 | — | — |
| `third_party/notices/1327309babc5f34582ae4731b9022c75ff6fa9903eb17cfd113f4abae95b898b.txt` | .txt 文件 | — | — |
| `third_party/notices/13361f93b3db60ddb43f8fdc97ba469461019bbf7589f6bde833eb3d995d2497.txt` | .txt 文件 | — | — |
| `third_party/notices/15656cc11a8331f28c0986b8ab97220d3e76f98e60ed388b5ffad37dfac4710c.txt` | .txt 文件 | — | — |
| `third_party/notices/1847e0e0698142ed4347c1441a9fa81c8fbddd44b1d8bbcd5e3647f991759d7f.txt` | .txt 文件 | — | — |
| `third_party/notices/1954992a2b32e8a2af24a4c11b726902e344c1934b947a77f04d404908f8db30.txt` | .txt 文件 | — | — |
| `third_party/notices/1a2f5c12ddc934d58956aa5dbdd3255fe55fd957633ab7d0d39e4f0daa73f7df.txt` | .txt 文件 | — | — |
| `third_party/notices/1abdbbd4e3f95e56c79d4a8af190254c23ddb14db34aadadfafef9c3af041113.txt` | .txt 文件 | — | — |
| `third_party/notices/1af262e6647807eecaec988ecf2b783fb8fdbdecba396d582c1aab90615f6845.txt` | .txt 文件 | — | — |
| `third_party/notices/1bc7e6f475b3ec99b7e2643411950ae2368c250dd4c5c325f80f9811362a94a1.txt` | .txt 文件 | — | — |
| `third_party/notices/1e27e28eafbc439fd153d0cca093fcb9ca83f269d93393e641ce5664181fd41b.txt` | .txt 文件 | — | — |
| `third_party/notices/1ee376fc340e0aa6ad6a3581c94126e741468705096ac92263048a21daa86460.txt` | .txt 文件 | — | — |
| `third_party/notices/1f14f9ce70a5fdedab449bb32cd7d3f20e6e9d18c2a2b74221fc203db8684d43.txt` | .txt 文件 | — | — |
| `third_party/notices/209fbbe0ad52d9235e37badf9cadfe4dbdc87203179c0899e738b39ade42177b.txt` | .txt 文件 | — | — |
| `third_party/notices/20c097d0de27e2adc179140a3d542091951a030699c7e1c78655f2a2d08d4e3e.txt` | .txt 文件 | — | — |
| `third_party/notices/20c7855c364d57ea4c97889a5e8d98470a9952dade37bd9248b9a54431670e5e.txt` | .txt 文件 | — | — |
| `third_party/notices/216486f29671a4262efe32af6d84a75bef398127f8c5f369b5c8305983887a06.txt` | .txt 文件 | — | — |
| `third_party/notices/219920e865eee70b7dcfc948a86b099e7f4fe2de01bcca2ca9a20c0a033f2b59.txt` | .txt 文件 | — | — |
| `third_party/notices/2346961b4509d62a2f1c9327f84c64958593d84d9c3d87dd8fee45e3de1a9a58.txt` | .txt 文件 | — | — |
| `third_party/notices/23c23145f6eac25c28cdcc03d38506a5712a9a8cffb5bd5301457f6173ea696e.txt` | .txt 文件 | — | — |
| `third_party/notices/23f18e03dc49df91622fe2a76176497404e46ced8a715d9d2b67a7446571cca3.txt` | .txt 文件 | — | — |
| `third_party/notices/246041b6ecf9bc32d718a62c57877c78b5eb397b6467e74ed7ae2626ab189c30.txt` | .txt 文件 | — | — |
| `third_party/notices/248378d0a3383c173fb925f17141b88e71580b3ba17ddc6ac3d2a344683232ab.txt` | .txt 文件 | — | — |
| `third_party/notices/249fdb6694467dd615b259f7ddde07be3f8ae5a72cecebb0e24f6629af4215fe.txt` | .txt 文件 | — | — |
| `third_party/notices/2510d4cde8c4e13d8c54b9fe2a9d144daf567ec8d02832f1454e7ca2d58cdda6.txt` | .txt 文件 | — | — |
| `third_party/notices/268872b9816f90fd8e85db5a28d33f8150ebb8dd016653fb39ef1f94f2686bc5.txt` | .txt 文件 | — | — |
| `third_party/notices/275c491d6d1160553c32fd6127061d7f9606c3ea25abfad6ca3f6ed088785427.txt` | .txt 文件 | — | — |
| `third_party/notices/27995d58ad5c1145c1a8cd86244ce844886958a35eb2b78c6b772748669999ac.txt` | .txt 文件 | — | — |
| `third_party/notices/282a21b0710441c364025461a447362daf18f5798a7b72ae2f801a2aa536da51.txt` | .txt 文件 | — | — |
| `third_party/notices/29e9fe5074bd27e0e5d5d110394fbbcd841baee2651a3c4b4560a632702cede4.txt` | .txt 文件 | — | — |
| `third_party/notices/2aa92cada6431e75615e3fe6cb1a9082c98f777d48ae1c087c0da0e37f7b8bff.txt` | .txt 文件 | — | — |
| `third_party/notices/2b50b5084eee99480311fcafdcacb9b87a5bc4c0872de89511fde15b1341ad99.txt` | .txt 文件 | — | — |
| `third_party/notices/2cdce1ff4ca8f455ef169691ea493407e23c32ecdea5fd9b3a6fc82be5b49b5a.txt` | .txt 文件 | — | — |
| `third_party/notices/2d56a37f3d1e461f6b1539ab94e0e6bcc55443e376098aee85ac3b2890860290.txt` | .txt 文件 | — | — |
| `third_party/notices/2dd0a109751e939dec3f80ddcfbc1ba91553f18c574399e85c159632182a2c0a.txt` | .txt 文件 | — | — |
| `third_party/notices/3085885678bb161f6c472bbd331f66a2550b555eb76128f7f8247779128199c0.txt` | .txt 文件 | — | — |
| `third_party/notices/30fefc3a7d6a0041541858293bcbea2dde4caa4c0a5802f996a7f7e8c0085652.txt` | .txt 文件 | — | — |
| `third_party/notices/3234ac55816264ee7b6c7ee27efd61cf0a1fe775806870e3d9b4c41ea73c5cb1.txt` | .txt 文件 | — | — |
| `third_party/notices/32b1062f7da84967e7019d01ab805935caa7ab7321a7ced0e30ebe75e5df1670.txt` | .txt 文件 | — | — |
| `third_party/notices/35242e7a83f69875e6edeff02291e688c97caafe2f8902e4e19b49d3e78b4cab.txt` | .txt 文件 | — | — |
| `third_party/notices/378f5840b258e2779c39418f3f2d7b2ba96f1c7917dd6be0713f88305dbda397.txt` | .txt 文件 | — | — |
| `third_party/notices/3823dda7cf046602f4b4e77ec8e227863dc4736037cc85bb33d9f19febe16bb7.txt` | .txt 文件 | — | — |
| `third_party/notices/3840c5c0c61c294264d2dd77b8777be6ddd90121ef4e0e64abcd22edea581d6e.txt` | .txt 文件 | — | — |
| `third_party/notices/391a5396cec6230bfabd4ef4eb2350eb895bc5efce377a2218f5702ed020d3e3.txt` | .txt 文件 | — | — |
| `third_party/notices/3a7c3f0b887abb7c638faf022d29257418458614c6724b120ceeffb279f9c7d2.txt` | .txt 文件 | — | — |
| `third_party/notices/3b2dbf86845042813be71eecfea49de557bb4ea908b9b15f5b285259714fa183.txt` | .txt 文件 | — | — |
| `third_party/notices/3c92a19e541755a97e51b4c963aa4335bbf93b64574dfbc36a5636c2899f3ab9.txt` | .txt 文件 | — | — |
| `third_party/notices/3e0af25fdd06aa9586ae97adb00ea927ebe5a3805ac77d2d3a81ce5f55693333.txt` | .txt 文件 | — | — |
| `third_party/notices/3fa4ca83dcc9237839b1bdeb2e6d16bdfb5ec0c5ce42b24694d8bbf0dcbef72c.txt` | .txt 文件 | — | — |
| `third_party/notices/40be1e77825d7e49485a2e43d89bed29dfff29f8f529e71d3c683656021f0d08.txt` | .txt 文件 | — | — |
| `third_party/notices/4108245a1f2df9d4e94df8abed5b4ba0759bb2f9b40a6b939f1be141077ae50b.txt` | .txt 文件 | — | — |
| `third_party/notices/42a35170233e83e18856792e748de4c1ce4a63b2afce9a370c89ef3fe23f9f2d.txt` | .txt 文件 | — | — |
| `third_party/notices/42fa16951ce7f24b5a467a40e5b449a1d41e662f97ca779864f053f39e097737.txt` | .txt 文件 | — | — |
| `third_party/notices/436bc5a105d8e57dcd8778730f3754f7bf39c14d2f530e4cde4bd2d17a83ec3d.txt` | .txt 文件 | — | — |
| `third_party/notices/4455bf75a91154108304cb283e0fea9948c14f13e20d60887cf2552449dea3b1.txt` | .txt 文件 | — | — |
| `third_party/notices/457b464bc0fba8a3d67d2458569104f5611869f0c1563a1a12d9c51a0bca9261.txt` | .txt 文件 | — | — |
| `third_party/notices/45adbcb6d50e4b2875f22f2b997bbf6689c6825fbf7e8285a29ed35896dbfa21.txt` | .txt 文件 | — | — |
| `third_party/notices/45f522cacecb1023856e46df79ca625dfc550c94910078bd8aec6e02880b3d42.txt` | .txt 文件 | — | — |
| `third_party/notices/46a65cffd1ea955132d95a8dd921640714a8d6b537d2e4e482d31145ae95b603.txt` | .txt 文件 | — | — |
| `third_party/notices/4cada0bd02ea3692eee6f16400d86c6508bbd3bafb2b65fed0419f36d4f83e8f.txt` | .txt 文件 | — | — |
| `third_party/notices/4da95ec4ecb65b738d470b7d762894ad9c97da93e6cbfb18b570fc2c96f4b871.txt` | .txt 文件 | — | — |
| `third_party/notices/4dbda04344456f09a7a588140455413a9ac59b6b26a1ef7cdf9c800c012d87f0.txt` | .txt 文件 | — | — |
| `third_party/notices/4e171f2251b1170c0a6c9e836a36605565eee238cd64abf50ad43a01c9412ce4.txt` | .txt 文件 | — | — |
| `third_party/notices/4f6bd11a0f17fe5b085ace1daaedb7b002a08316850dd9577c246c6a68a68e8c.txt` | .txt 文件 | — | — |
| `third_party/notices/508a77d2e7b51d98adeed32648ad124b7b30241a8e70b2e72c99f92d8e5874d1.txt` | .txt 文件 | — | — |
| `third_party/notices/516b24e051bf5630880ebbd55c40a25ce9552ebaf8970a53e8976eb70e522406.txt` | .txt 文件 | — | — |
| `third_party/notices/523a42c25d245dde9c015f882cec7f4555aad883382a6cf19b4b7d9b2cd5419b.txt` | .txt 文件 | — | — |
| `third_party/notices/54a744942eb3fa63a74d8d359989ed6962c04f3f10ff20cfa08ff8aa7efbe4e6.txt` | .txt 文件 | — | — |
| `third_party/notices/553fffcd9b1cb158bc3e9edc35da85ca5c3b3d7d2e61c883ebcfa8a65814b583.txt` | .txt 文件 | — | — |
| `third_party/notices/5734ed989dfca1f625b40281ee9f4530f91b2411ec01cb748223e7eb87e201ab.txt` | .txt 文件 | — | — |
| `third_party/notices/573f5227db835cd30bbdd3aed3f82615f80119a4d5c82b4daf642dbfe2b6afde.txt` | .txt 文件 | — | — |
| `third_party/notices/592dc80f1a865d20d61a2006a2d29ce34a2bc28cd7e868ab300fdeed6da154ca.txt` | .txt 文件 | — | — |
| `third_party/notices/59a1fdac3bd550043599bd159fd70f09a1108c2b09e3751d39b11e1ff8e51f00.txt` | .txt 文件 | — | — |
| `third_party/notices/5cc390ab5e5e6507f467368cbab1297552d64bfd863f4b496c7928508bcfefd8.txt` | .txt 文件 | — | — |
| `third_party/notices/5e05b024f653a5ce199e77cbbbd42fb5553562ec714b819421ed0c3e552a75d7.txt` | .txt 文件 | — | — |
| `third_party/notices/60a7062291b01ba068f300612cdbdc20382ac1d4934f07bcdd7167c15299f309.txt` | .txt 文件 | — | — |
| `third_party/notices/61d383b05b87d78f94d2937e2580cce47226d17823c0430fbcad09596537efcf.txt` | .txt 文件 | — | — |
| `third_party/notices/62065228e42caebca7e7d7db1204cbb867033de5982ca4009928915e4095f3a3.txt` | .txt 文件 | — | — |
| `third_party/notices/6226d0632e2e1a80c23597e964da9812ae193c535fe058154afb034e94167aa5.txt` | .txt 文件 | — | — |
| `third_party/notices/62c7a1e35f56406896d7aa7ca52d0cc0d272ac022b5d2796e7d6905db8a3636a.txt` | .txt 文件 | — | — |
| `third_party/notices/6485b8ed310d3f0340bf1ad1f47645069ce4069dcc6bb46c7d5c6faf41de1fdb.txt` | .txt 文件 | — | — |
| `third_party/notices/65f94e99ddaf4f5d1782a6dae23f35d4293a9a01444a13135a6887017d353cee.txt` | .txt 文件 | — | — |
| `third_party/notices/6652c868f35dfe5e8ef636810a4e576b9d663f3a17fb0f5613ad73583e1b88fd.txt` | .txt 文件 | — | — |
| `third_party/notices/66a3107d5ad6a058aab753eaac2047ccb2ed0e39465dd0fe5844da3e300d5172.txt` | .txt 文件 | — | — |
| `third_party/notices/68653aaa727a2bfa31b7a751e31701ce33c49d695c12dd291a07d1c54da4c14b.txt` | .txt 文件 | — | — |
| `third_party/notices/6a2e0ade09a7d5f816f11566fee2b151b32235a7fad52b41d49cce96f833c1a9.txt` | .txt 文件 | — | — |
| `third_party/notices/6ac8711fb340c62ce0a4ecd463342d3fa0e8e70de697c863a2e1c0c53006003c.txt` | .txt 文件 | — | — |
| `third_party/notices/6b7374c39a57e57fc2c38eb529c4c88340152b10f51dd5ae2d819dfa67f61715.txt` | .txt 文件 | — | — |
| `third_party/notices/6caa651183dd30c01d321ad676a7505ec533db132c8c0b081764621f77dfc6a0.txt` | .txt 文件 | — | — |
| `third_party/notices/6cec81441b2ab2b5090954c1fb5d0bcca81b86487b5849061fa8952d20ef67d4.txt` | .txt 文件 | — | — |
| `third_party/notices/6cfe51b21bd30814a17d34967ae9372bd7ec3ea043afafbf2f0ec0fc6371d7a1.txt` | .txt 文件 | — | — |
| `third_party/notices/6d41e05f1d54fe726997cb0334ec539f1dff50600b1d5d90462ec2b392770ced.txt` | .txt 文件 | — | — |
| `third_party/notices/6df43f6f4b5d4587f3d8d71e45532c688fd168afa5fe89d571cb32fa09c4ef51.txt` | .txt 文件 | — | — |
| `third_party/notices/6e5e117324afd944dcf67f36cf329843bc1a92229a8cd9bb573d7a83130fea7d.txt` | .txt 文件 | — | — |
| `third_party/notices/6efb0476a1cc085077ed49357026d8c173bf33017278ef440f222fb9cbcb66e6.txt` | .txt 文件 | — | — |
| `third_party/notices/70c9d40f1f9545c3f133b8a67206e89da850f6468eed072281bb3701514114a9.txt` | .txt 文件 | — | — |
| `third_party/notices/7101390b4c8edd752f4c0de47f35d61b44d9cf0ee8dd032115e25644e277cfff.txt` | .txt 文件 | — | — |
| `third_party/notices/7365cc8878a1d7ce155a58c4ca09c3d7a6be413efa5334a80ea842912b669349.txt` | .txt 文件 | — | — |
| `third_party/notices/73b9dc2e79c7308998dd30296e073aefaefb944a68fb89aa412c23c0edcabcaa.txt` | .txt 文件 | — | — |
| `third_party/notices/752daf2fb234ca4a1fa372c073fe127f44b7b90fd2529ae44273a64f9d53da7a.txt` | .txt 文件 | — | — |
| `third_party/notices/7576269ea71f767b99297934c0b2367532690f8c4badc695edf8e04ab6a1e545.txt` | .txt 文件 | — | — |
| `third_party/notices/769f80b5bcb42ed0af4e4d2fd74e1ac9bf843cb80c5a29219d1ef3544428a6bb.txt` | .txt 文件 | — | — |
| `third_party/notices/77257f3d2181236b1aee78920238062ae64efe13c5d858b2db126e79c9e1b14f.txt` | .txt 文件 | — | — |
| `third_party/notices/799e9ca9d179295ef372f25d3769cdda7d25bb2668add6a6a1e22d1e4c678b8d.txt` | .txt 文件 | — | — |
| `third_party/notices/7a65c85c057a5538fdd8215b7aa2f3e0353f3b07c3e00bb409070b2b81375895.txt` | .txt 文件 | — | — |
| `third_party/notices/7ad3ea8ca3caf894db98c3f31d5d4949173ffa93c883ef19a9e529ad48960f8c.txt` | .txt 文件 | — | — |
| `third_party/notices/7b4c9a3946dfcea7967582760e963e27799e225dcf20565c8ef55324bb017427.txt` | .txt 文件 | — | — |
| `third_party/notices/7b63ecd5f1902af1b63729947373683c32745c16a10e8e6292e2e2dcd7e90ae0.txt` | .txt 文件 | — | — |
| `third_party/notices/7ca6700600dfa9c9497bf5556365067daa802c871ea78239f129309c7a2048f7.txt` | .txt 文件 | — | — |
| `third_party/notices/7cbb56d1b5d83d735056b363ab20958524120afafc4ad8206e6be98cdec5d737.txt` | .txt 文件 | — | — |
| `third_party/notices/7e98bed7f100747aaae7d82ab94fbe6b76fd6b84b09a3aaa413bff8196d0fbb1.txt` | .txt 文件 | — | — |
| `third_party/notices/7eb62bd5765467f8b6f1b610054b414c0e21cb9e32b1b70fb487b13363e6798a.txt` | .txt 文件 | — | — |
| `third_party/notices/80f275e90d799911ed3830a7f242a2ef5a4ade2092fe0aa07bfb2d2cf2f2b95e.txt` | .txt 文件 | — | — |
| `third_party/notices/816000f9c28f7005d931c77636eb79fa7020071eb0f6e6a995515dfccd3559cb.txt` | .txt 文件 | — | — |
| `third_party/notices/8173d5c29b4f956d532781d2b86e4e30f83e6b7878dce18c919451d6ba707c90.txt` | .txt 文件 | — | — |
| `third_party/notices/8177f97513213526df2cf6184d8ff986c675afb514d4e68a404010521b880643.txt` | .txt 文件 | — | — |
| `third_party/notices/8267348d5af1262c11d1a08de2f5afc77457755f1ac658627dd9acf71011d615.txt` | .txt 文件 | — | — |
| `third_party/notices/831e0f43ad0bf014c1c4fec5767aae470434c1d66d6e671be2d823e729063e25.txt` | .txt 文件 | — | — |
| `third_party/notices/838118388fe5c2e7f1dbbaeed13e1c7f3ebf88be91319c7c1d77c18e987d1a50.txt` | .txt 文件 | — | — |
| `third_party/notices/83c1763356e822adde0a2cae748d938a73fdc263849ccff6b27776dff213bd32.txt` | .txt 文件 | — | — |
| `third_party/notices/84b34dd7608f7fb9b17bd588a6bf392bf7de504e2716f024a77d89f1b145a151.txt` | .txt 文件 | — | — |
| `third_party/notices/8569ebf6bf52937b961d9c9c934d8400a2bb6b09651a9afacbb3fc18fe5c09b1.txt` | .txt 文件 | — | — |
| `third_party/notices/861399f8c21c042b110517e76dc6b63a2b334276c8cf17412fc3c8908ca8dc17.txt` | .txt 文件 | — | — |
| `third_party/notices/86dd7f026f916daf7511e39951ad8ea8cf55a8db67ae64060dacf829761c18f3.txt` | .txt 文件 | — | — |
| `third_party/notices/8764a597675778ddfd4e25f81b08a05dbcf089ac05662df7613fe67f150e3aa2.txt` | .txt 文件 | — | — |
| `third_party/notices/898b1ae9821e98daf8964c8d6c7f61641f5f5aa78ad500020771c0939ee0dea1.txt` | .txt 文件 | — | — |
| `third_party/notices/8a35369f3ca263b3c62fbb5032947e53b6bfebc6c8a4d1bb982de1c069f6fba5.txt` | .txt 文件 | — | — |
| `third_party/notices/8ada45cd9f843acf64e4722ae262c622a2b3b3007c7310ef36ac1061a30f6adb.txt` | .txt 文件 | — | — |
| `third_party/notices/8b43ce8accd61e9d370b5ca9e9c4f953279b5c239926c62315b40e24df51b726.txt` | .txt 文件 | — | — |
| `third_party/notices/8b6e9feec03e7c9a5facb26855cecd31662bf989b636bcfe79521bdf8ac863f0.txt` | .txt 文件 | — | — |
| `third_party/notices/8bb1b50b0e5c9399ae33bd35fab2769010fa6c14e8860c729a52295d84896b7a.txt` | .txt 文件 | — | — |
| `third_party/notices/8bce3b45e49ecd1461f223b46de133d8f62cd39f745cfdaf81bee554b908bd42.txt` | .txt 文件 | — | — |
| `third_party/notices/8ce0830173fdac609dfb4ea603fdc002c2f4af0dc9b1a005653f5da9cf534b18.txt` | .txt 文件 | — | — |
| `third_party/notices/8eb4fb5a6505da473ee195f326007c8c7e28357e3e6a11e293ce2a480384030c.txt` | .txt 文件 | — | — |
| `third_party/notices/90bf2d659c43045111b65c733ab2a6d4cbcb422a098368c8c58a9ba3db4ed0c5.txt` | .txt 文件 | — | — |
| `third_party/notices/925074fd86b0b58c673359436f49289c2034372a6cfb6be2a138982d6694384b.txt` | .txt 文件 | — | — |
| `third_party/notices/95bd3988beee069fa2848f648dab43cc6e0b2add2ad6bcb17360caf749802bcc.txt` | .txt 文件 | — | — |
| `third_party/notices/9702de7e4117a8e2b20dafab11ffda58c198aede066406496bef670d40a22138.txt` | .txt 文件 | — | — |
| `third_party/notices/97d3424e347e8fa236806725ce9837bb453d4dfc9ce1d4733fd6023a8038000a.txt` | .txt 文件 | — | — |
| `third_party/notices/97e4d3aa7a9e8ac31979c16ca8bb2b628a9cb72c3362185ad2bf4ad77f43551f.txt` | .txt 文件 | — | — |
| `third_party/notices/98181e7249d0c01737645ec982499ce99a0f07eb8f7d625b8840d799d10dbc01.txt` | .txt 文件 | — | — |
| `third_party/notices/9a6d7a3c1b8edcc706c4b6c37f8dae9a77f02c7f9051df603f975db136b55419.txt` | .txt 文件 | — | — |
| `third_party/notices/9b166edfb0b4b70f1e8b2fdaae320b0acd977c520e0fb95fa881f54f68e724e3.txt` | .txt 文件 | — | — |
| `third_party/notices/9c5a80639a57c1c945570e7ebbca0706305849ce3c098021325cca9db2f7acc4.txt` | .txt 文件 | — | — |
| `third_party/notices/9cfc9c9a4608501b5da3746948d2be2dd709ad51f6bcb0c1c685760ee3dde31f.txt` | .txt 文件 | — | — |
| `third_party/notices/9d185ac6703c4b0453974c0d85e9eee43e6941009296bb1f5eb0b54e2329e9f3.txt` | .txt 文件 | — | — |
| `third_party/notices/9df9ba60a11af705f2e451b53762686e615d86f76b169cf075c3237730dbd7e2.txt` | .txt 文件 | — | — |
| `third_party/notices/9ebf8c4cc0b735ca13a766451f7b8097db3185975ceb2ba94b5abf439156a91f.txt` | .txt 文件 | — | — |
| `third_party/notices/a016cb0f66f4aca928d93608f34ba342ecaff292c652793113c8b007bb7b1ad9.txt` | .txt 文件 | — | — |
| `third_party/notices/a11232911aa0d746688b560af367728021184084eeb6328a1922d60925c5eda0.txt` | .txt 文件 | — | — |
| `third_party/notices/a2010f343487d3f7618affe54f789f5487602331c0a8d03f49e9a7c547cf0499.txt` | .txt 文件 | — | — |
| `third_party/notices/a60eea817514531668d7e00765731449fe14d059d3249e0bc93b36de45f759f2.txt` | .txt 文件 | — | — |
| `third_party/notices/a65fcc5a1095fc33cc37e4fff69366e49d7e92f613558a2b95ed1b70e33758b4.txt` | .txt 文件 | — | — |
| `third_party/notices/a6b7260485462860838b76ad1846d21f1605e6d239141c3aa949a601d992676c.txt` | .txt 文件 | — | — |
| `third_party/notices/a6cba85bc92e0cff7a450b1d873c0eaa2e9fc96bf472df0247a26bec77bf3ff9.txt` | .txt 文件 | — | — |
| `third_party/notices/a825bd853ab71619a4923d7b4311221427848070ff44d990da39b0b274c1683f.txt` | .txt 文件 | — | — |
| `third_party/notices/a9040321c3712d8fd0b09cf52b17445de04a23a10165049ae187cd39e5c86be5.txt` | .txt 文件 | — | — |
| `third_party/notices/aaff376532ea30a0cd5330b9502ad4a4c8bf769c539c87ffe78819d188a18ebf.txt` | .txt 文件 | — | — |
| `third_party/notices/ab499c75a0f0da8e0fe83bf9ba3a27e5c39705310f07107c6c66b69958d2401c.txt` | .txt 文件 | — | — |
| `third_party/notices/acc9e236b0011c638714a16f5634fa5bcd3be111182e237c3049db700c3521e2.txt` | .txt 文件 | — | — |
| `third_party/notices/ae895c8576e682f310fb70d93d9f99b1dd82872094c54a8f6cdfe2ca5c2d6ecb.txt` | .txt 文件 | — | — |
| `third_party/notices/aed7b1758e35afa0cd0fde059d61950747ca11cd0e5e169cb21c11608daed772.txt` | .txt 文件 | — | — |
| `third_party/notices/af59cea35d7f5e2777a713b8d155d65efa2c339eb43f3c14e868c6ac8506edad.txt` | .txt 文件 | — | — |
| `third_party/notices/af8a1cdcbe552c0378784bdb3e2d427bdfd6fca5d3af58df875c5cafa7c5a58b.txt` | .txt 文件 | — | — |
| `third_party/notices/b1181a40b2a7b25cf66fd01481713bc1005df082c53ef73e851e55071b102744.txt` | .txt 文件 | — | — |
| `third_party/notices/b38f11f6096706e6de553dabe2a7ed142d59b6fa8c97e290c67496154745cdd5.txt` | .txt 文件 | — | — |
| `third_party/notices/b40930bbcf80744c86c46a12bc9da056641d722716c378f5659b9e555ef833e1.txt` | .txt 文件 | — | — |
| `third_party/notices/b495047bd93a9b06913511076f504daba17d5bbeb3e0650f3bb53a4220329c57.txt` | .txt 文件 | — | — |
| `third_party/notices/b5b413d7421d728c14f33d78198d6e255a0018beef717d78c4c3f6188be3dfb4.txt` | .txt 文件 | — | — |
| `third_party/notices/b63e167d61ced1d872a588c5ac764b0dda477d62209dc4f6b6bfea5517d0a24c.txt` | .txt 文件 | — | — |
| `third_party/notices/b7e650f3fce5c53249d1cdc608b54df156a97edd636cf9d23498d0cfe7aec63e.txt` | .txt 文件 | — | — |
| `third_party/notices/b9b7e5d4bf8857061fbecab39ef1923644eba639337af22d7ad0bb9b3ce59c49.txt` | .txt 文件 | — | — |
| `third_party/notices/b9eb266294324f672cbe945fe8f2e32f85024f0d61a1a7d14382cdde0ac44769.txt` | .txt 文件 | — | — |
| `third_party/notices/bcd33574c27f6080227850c848840f9a82e3c3d55747d231d2b8ac78c0766de0.txt` | .txt 文件 | — | — |
| `third_party/notices/bdb0a645ea18c60507d0368379b1ac5474b92255fcc2d115e07486a7672ba526.txt` | .txt 文件 | — | — |
| `third_party/notices/bf5a93d1014429b43e01c57d45bea928748fbf37d059306145a1a0a91aec2014.txt` | .txt 文件 | — | — |
| `third_party/notices/c16f8dcf1a368b83be78d826ea23de4079fe1b4469a0ab9ee20563f37ff3d44b.txt` | .txt 文件 | — | — |
| `third_party/notices/c27cb4df201e3f85a6bef8fedb5b2357acfd9bed19b271c5f6fdfcf774d62cd0.txt` | .txt 文件 | — | — |
| `third_party/notices/c2cfccb812fe482101a8f04597dfc5a9991a6b2748266c47ac91b6a5aae15383.txt` | .txt 文件 | — | — |
| `third_party/notices/c3fbe6b3ba4ffe05a2afc603e971c9ce38e52481634a858110351595217cf027.txt` | .txt 文件 | — | — |
| `third_party/notices/c5fd0e8603d3df743355b546121e6fe0f4ef8ff455c5a85c1681fd3ae520e153.txt` | .txt 文件 | — | — |
| `third_party/notices/c6596eb7be8581c18be736c846fb9173b69eccf6ef94c5135893ec56bd92ba08.txt` | .txt 文件 | — | — |
| `third_party/notices/c71d239df91726fc519c6eb72d318ec65820627232b2f796219e87dcf35d0ab4.txt` | .txt 文件 | — | — |
| `third_party/notices/c77a4cf9da729987d0fe7ccd811e3bd27393914ddf3d23467c18cc22954513b3.txt` | .txt 文件 | — | — |
| `third_party/notices/c79a7fea0e3cac04cd43f20e7b648e5a0ff8fa5344e644b0ee09ca1162b62747.txt` | .txt 文件 | — | — |
| `third_party/notices/c8167fdeeed46d3f244d3f85c5bf998ce889343691c32be2c61a8bc4b5c08333.txt` | .txt 文件 | — | — |
| `third_party/notices/c962ee4d1d05ddc138b202b2540219ebc57893fcf97b364852094a9a94ce1365.txt` | .txt 文件 | — | — |
| `third_party/notices/c986bcdb83103d4ddf58aeb7b5302359782e54dc4eea14a0cc27c62dcbd50729.txt` | .txt 文件 | — | — |
| `third_party/notices/c9a75f18b9ab2927829a208fc6aa2cf4e63b8420887ba29cdb265d6619ae82d5.txt` | .txt 文件 | — | — |
| `third_party/notices/c9bff75738922193e67fa726fa225535870d2aa1059f91452c411736284ad566.txt` | .txt 文件 | — | — |
| `third_party/notices/cb3c929a05e6cbc9de9ab06a4c57eeb60ca8c724bef6c138c87d3a577e27aa14.txt` | .txt 文件 | — | — |
| `third_party/notices/cb5aedb296c5246d1f22e9099f925a65146f9f0d6b4eebba97fd27a6cdbbab2d.txt` | .txt 文件 | — | — |
| `third_party/notices/cc02a53316678ca2575cc69d12daa7b1833935d4b7742c31fbab7bd74a481077.txt` | .txt 文件 | — | — |
| `third_party/notices/ce7bc3499fee93d5022ef430d5e4201e79a6d9154f3974e42f41349f0569e09b.txt` | .txt 文件 | — | — |
| `third_party/notices/cf90d659de5c1e6418267ab8043b756e65508ee5d8d50b29eb2d2fe444c2c3eb.txt` | .txt 文件 | — | — |
| `third_party/notices/cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30.txt` | .txt 文件 | — | — |
| `third_party/notices/d1b0449e5478c574ba4f686c2656df7fe77d66821a61f8b6ed3378a58ed9a811.txt` | .txt 文件 | — | — |
| `third_party/notices/d201d14804d3bcd3b944147173175e4abfbd838b7c8069b6bd3452496bf13e6c.txt` | .txt 文件 | — | — |
| `third_party/notices/d2e7ec5355c96eeade56b09187ceb48a6a30299da3ce7531a66d3d11405ab963.txt` | .txt 文件 | — | — |
| `third_party/notices/d30047bca3b516639339a3c279bb84c3483124fb5a9dafe3c75056a85090e745.txt` | .txt 文件 | — | — |
| `third_party/notices/d3174ad63e721d4c9dccb8ad4320848992d314369bc46319720b5802c9153fe9.txt` | .txt 文件 | — | — |
| `third_party/notices/d49f02a020f14eed5c36d743d6bc43199b137a6f5ae608328fa093d0301f7a29.txt` | .txt 文件 | — | — |
| `third_party/notices/d517148a36db1081efe894d3534c5c3d2694d1fea434f8b0c5a5871016374495.txt` | .txt 文件 | — | — |
| `third_party/notices/d678c20826e1392578508e1c78649a1e3c31bda05ef4388d967dbd654461b140.txt` | .txt 文件 | — | — |
| `third_party/notices/d69f24ad84ec2ade64c0b68bdb31b41170e997b158370342056918329cc9af1e.txt` | .txt 文件 | — | — |
| `third_party/notices/d6fde6c28ecbccfc7f6d97c0badbb14bbea2cc8f5e81a8c1537204bdfed9a6d5.txt` | .txt 文件 | — | — |
| `third_party/notices/d8621ec2eee5b9ca3c65f8492505f3590de8574fac0fdf5132a77232dba47abc.txt` | .txt 文件 | — | — |
| `third_party/notices/db11fec9946737df39ca3898d9cd8c10ec6f6c3a884a6802b0ad0b81b4e8f23a.txt` | .txt 文件 | — | — |
| `third_party/notices/dc91f8200e4b2a1f9261035d4c18c33c246911a6c0f7b543d75347e61b249cff.txt` | .txt 文件 | — | — |
| `third_party/notices/dd5c1c9668512530fa5a96e4c29ac4033d70a7eeb0eed7a42fddb6dd794ebdbb.txt` | .txt 文件 | — | — |
| `third_party/notices/df9cfd06d8a44d9a671eadd39ffd97f166481da015a30f45dfd27886209c5922.txt` | .txt 文件 | — | — |
| `third_party/notices/e021c8dfcb52f12bc62d0405c14b5273fab253ae593852a23efc5a66b6bfc0f8.txt` | .txt 文件 | — | — |
| `third_party/notices/e0456cbab4f7b5e7203e678faff37eadbdfef02e822db3b7a52a1dd9d3dc514a.txt` | .txt 文件 | — | — |
| `third_party/notices/e10114e6e40f3d0311c401ca25245ac5ef459a43c20f976fd63f03e816f5741f.txt` | .txt 文件 | — | — |
| `third_party/notices/e11eff681f6f0eb76dbea5787b100d646e4eb5d711e50cb5c9032595f6ca6a68.txt` | .txt 文件 | — | — |
| `third_party/notices/e32ff4e00d9d94930537635291da39e7e612703334bf6fde8c7f1686fe8a45a2.txt` | .txt 文件 | — | — |
| `third_party/notices/e3ba223bb1423f0aad8c3dfce0fe3148db48926d41e6fbc3afbbf5ff9e1c89cb.txt` | .txt 文件 | — | — |
| `third_party/notices/e5313db48cd388bb81b5f748aa9ba8b979e592e49ca7cc612ad8c4b01168f6f2.txt` | .txt 文件 | — | — |
| `third_party/notices/e620971c29d750df627f71f4e629618ef8fcbbea134ab95b344fc0c1a757cad1.txt` | .txt 文件 | — | — |
| `third_party/notices/e72111c52b7d96ebe25348dee19f0744f444d3c95ae6b1ecb6ccaecc5bce05ba.txt` | .txt 文件 | — | — |
| `third_party/notices/ea021d8c6383c84d19c15ce90d3b1602cf448fdcc0bf3772c98e43c7bf1bf1d1.txt` | .txt 文件 | — | — |
| `third_party/notices/ea084a2373ebc1f0902c09266e7bf25a05ab3814c1805bb017ffa7308f90c061.txt` | .txt 文件 | — | — |
| `third_party/notices/eaf40297c75da471f7cda1f3458e8d91b4b2ec866e609527a13acfa93b638652.txt` | .txt 文件 | — | — |
| `third_party/notices/eba684204073ed715c4abb48129acdfd2bff8ae48339e6a7da3b341d3027b7f0.txt` | .txt 文件 | — | — |
| `third_party/notices/ec353d4fecf7963b4c054384557e5dbc3c7a717997eb4a3815b315721a6aa75a.txt` | .txt 文件 | — | — |
| `third_party/notices/ecc269ef87fd38a1d98e30bfac9ba964a9dbd9315c3770fed98d4d7cb5882055.txt` | .txt 文件 | — | — |
| `third_party/notices/ecfbd60891497a52b66390c5a47ee86d83c2d20b6bf061fbe6cc99a6d54eb957.txt` | .txt 文件 | — | — |
| `third_party/notices/f1b2855ae21da69e0a02499e13f57f3be92db7abbbffe9a89f33e04e9e21ec81.txt` | .txt 文件 | — | — |
| `third_party/notices/f21c3bfdc47749b5912eb55f0661b2b8fd9696b3e09e7d97a1fc78fb52c3eb1b.txt` | .txt 文件 | — | — |
| `third_party/notices/f367c1b8e1aa262435251e442901da4607b4650e0e63a026f5044473ecfb90f2.txt` | .txt 文件 | — | — |
| `third_party/notices/f3c9fe731c701ed77fd5fbaac573872af04dc5869385eb9bd5e3c73c42713814.txt` | .txt 文件 | — | — |
| `third_party/notices/f428305bbf2e70fbd807af0f3c7ac1b7acfb95311640f451e9d2e48db6d7e96b.txt` | .txt 文件 | — | — |
| `third_party/notices/f5d934dc281b44e0003ee461ac740b18b6629a454decd872c774d34e4ee0b21d.txt` | .txt 文件 | — | — |
| `third_party/notices/f71452d91682fdae0ca948b18cfed53a953d1237740dd80371c76a5c1c7bbe91.txt` | .txt 文件 | — | — |
| `third_party/notices/f7715d38a3fa1b4ac97c5729740752505a39cb92ee83ab5b102aeb5eaa7cdea4.txt` | .txt 文件 | — | — |
| `third_party/notices/f78709143bb9643a3fd32071a371e261e14765cb69425831a4d1c586d2e72d0d.txt` | .txt 文件 | — | — |
| `third_party/notices/f7db81051789b729fea528a63ec4c938fdcb93d9d61d97dc8cc2e9df6d47f2a1.txt` | .txt 文件 | — | — |
| `third_party/notices/f97daf1a0124413dccf399a4e6626b4b74acd05282f80b6d64ac82225650b77a.txt` | .txt 文件 | — | — |
| `third_party/notices/f9c4c77baa3828004ee54b8a4f2db2e88ed44a6237a493965bf551fac0fcb62d.txt` | .txt 文件 | — | — |
| `third_party/notices/fa0d694967d5c279e70a5c7b7e4b9929e4c1c8c1b8506998e66fc2f1547b200a.txt` | .txt 文件 | — | — |
| `third_party/notices/fb77f0a9c53e473abe5103c8632ef9f0f2874d4fb3f17cb2d8c661aab9cee9d7.txt` | .txt 文件 | — | — |
| `third_party/notices/fd80a26fbb3f644af1fa994134446702932968519797227e07a1368dea80f0bc.txt` | .txt 文件 | — | — |
| `third_party/notices/ff3f1cd12af8866d9bde961d6cc40df774cd131d484de31d3170c4b02b21a7b5.txt` | .txt 文件 | — | — |
| `third_party/notices/ff8f68cb076caf8cefe7a6430d4ac086ce6af2ca8ce2c4e5a2004d4552ef52a2.txt` | .txt 文件 | — | — |
| `third_party/notices/fffe218c1e349e1d482a05677f2ce850502f88298174d77f6ac7c04821db7899.txt` | .txt 文件 | — | — |

#### `ui_host`

下级目录包括 `gpui_shell`、`photo_viewer`。

#### `ui_host/gpui_shell`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `ui_host/gpui_shell/Cargo.lock` | 本工作区 Rust 依赖版本锁 | — | — |
| `ui_host/gpui_shell/Cargo.toml` | Independent Cargo workspace for Co-op Tools GPUI 120Hz shell host. | `cargo check / cargo test / cargo build --manifest-path ui_host/gpui_shell/Cargo.toml` | N/A (build manifest). |
| `ui_host/gpui_shell/rust-toolchain.toml` | GPUI Rust 工具链固定版本 | — | — |

#### `ui_host/gpui_shell/.cargo`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `ui_host/gpui_shell/.cargo/config.toml` | Windows x64 Rust 静态 CRT 编译策略 | `target.x86_64-pc-windows-msvc.rustflags` | Cargo 构建机 |

#### `ui_host/gpui_shell/crates`

下级目录包括 `coop_shell`。

#### `ui_host/gpui_shell/crates/coop_shell`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `ui_host/gpui_shell/crates/coop_shell/Cargo.toml` | Crate manifest for CoopTools_GpuiShell (gpui-kit 0.13.0 host). | `library coop_gpui_shell and binary CoopTools_GpuiShell` | UI-Thread (GPUI main loop) + Win32 system probes. |
| `ui_host/gpui_shell/crates/coop_shell/build.rs` | Compile the branded Windows application resources with the local SDK. | `Cargo build script for the GPUI shell` | Single build process, no network or host configuration changes. |

#### `ui_host/gpui_shell/crates/coop_shell/resources`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `ui_host/gpui_shell/crates/coop_shell/resources/shell.manifest` | Windows 应用清单 | — | — |
| `ui_host/gpui_shell/crates/coop_shell/resources/shell.rc` | Windows 资源脚本 | — | — |

#### `ui_host/gpui_shell/crates/coop_shell/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `ui_host/gpui_shell/crates/coop_shell/src/assets.rs` | Composite GPUI AssetSource loading brand SVG and 24x24 vector icons. | `CoopAssets, coop_icon(), brand_logo_svg(), hero_illustration_key()` | Send+Sync AssetSource on workers, card image cache on the UI thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/catalog.rs` | 32 canonical ToolId catalog (1..=32), 5 module pages, and tool-map.json loader. | `ShellRoute, ModulePageId, ToolDescriptor, TOOL_CATALOG, ToolMapRegistry, resolve_tool_icon()` | Immutable static tables + OnceLock disk tool-map.json cache (Send+Sync). |
| `ui_host/gpui_shell/crates/coop_shell/src/command_palette.rs` | Ctrl+K modal command palette state, fuzzy filtering, and execution dispatch. | `CommandPaletteState, PaletteEntry, PaletteAction` | UI-Thread for state mutation; pure search methods are Send+Sync. |
| `ui_host/gpui_shell/crates/coop_shell/src/focus_dismiss.rs` | Central event-driven focus-loss/click-outside dismissal and single-flight surface routing. | `DismissGroup, DismissTracker, SurfaceRouter, plus GPUI/Win32 bridge helpers` | UI-thread GPUI callbacks; one blocking worker installs hooks only for unpinned no-activate. |
| `ui_host/gpui_shell/crates/coop_shell/src/focus_dismiss_gpui.rs` | GPUI Global bridge for central popup dismissal, group focus, and single-flight routing. | `install_window_observer, on_window_revealed, on_window_hidden, route_surface_show` | UI-Thread only; never performs nested App::update inside callbacks. |
| `ui_host/gpui_shell/crates/coop_shell/src/focus_dismiss_tests.rs` | Unit tests for central popup focus-dismiss, Search+QuickLook group, and warm routing. | `cargo test --manifest-path ui_host/gpui_shell/Cargo.toml --lib -- focus_dismiss::tests` | Standard Rust test threads (single-threaded / offline cargo test harness). |
| `ui_host/gpui_shell/crates/coop_shell/src/focus_dismiss_win32.rs` | Event-driven Win32 outside-click (WH_MOUSE_LL) and foreground watcher for WS_EX_NOACTIVATE. | `NoActivateWatcher, WatchEvent, live_foreground_hwnd, window_rect, root_hwnd_at_point` | Blocking Win32 message loop off UI thread; wakes GPUI async task via Waker (zero polling). |
| `ui_host/gpui_shell/crates/coop_shell/src/host_events.rs` | Receive validated host events independently of the kernel worker. | `Events::start, Events::next` | Blocking reads and waits off UI, GPUI task woken on delivery. |
| `ui_host/gpui_shell/crates/coop_shell/src/hotkeys.rs` | Convert shell shortcuts to the host's live hotkeys.ini overrides. | `render, import` | Settings load and explicit save on UI thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/i18n.rs` | 16-locale i18n dictionary loader backed by resources/i18n/locales/*.json. | `I18nCatalog, LOCALE_SPECS, LocaleSpec, resolve_locale_spec()` | Send+Sync. Cold sections initialize once across cloned catalogs. |
| `ui_host/gpui_shell/crates/coop_shell/src/integration.rs` | Native Win32 COM IShellLinkW shortcuts, portable Startup toggle, and traceless cleanup. | `create_shortcut_file(), install_user_shortcuts(), set_portable_autostart(), run_traceless_cleanup()` | Background worker threads only; never blocks GPUI UI render loop. |
| `ui_host/gpui_shell/crates/coop_shell/src/kernel_ipc.rs` | GPUI local named-pipe IPC client for CoopTools.Kernel.v1 protocol. | `KernelIpcClient, KernelCommand, KernelStatus, KernelIpcOutcome, encode/decode_ack` | Worker thread performs blocking pipe I/O; UI thread submits non-blocking requests. |
| `ui_host/gpui_shell/crates/coop_shell/src/launch.rs` | Resolve shell gestures separately from explicit Kernel.v1 operations. | `route, CoopShellView::launch` | Route on UI, read bounded Lua input off UI, submit via the serial IPC worker. |
| `ui_host/gpui_shell/crates/coop_shell/src/lib.rs` | Library root for Co-op Tools GPUI 120Hz shell primitives, IPC, i18n, and views. | `Re-exports theme, typography, assets, i18n, kernel_ipc, settings_store, catalog, views` | UI-Thread for GPUI views; Send+Sync for pure token/physics/i18n/IPC modules. |
| `ui_host/gpui_shell/crates/coop_shell/src/main.rs` | Runnable GPUI host entrypoint for CoopTools_GpuiShell. | `main() supports GUI launch, --probe-diagnostics, --smoke-render, --theme/mode/lang/route` | UI-Thread (GPUI main loop). |
| `ui_host/gpui_shell/crates/coop_shell/src/pipe.rs` | SID-local named pipe client with server identity checks and bounded I/O. | `connect, TimedPipe` | Blocking I/O workers only. |
| `ui_host/gpui_shell/crates/coop_shell/src/settings_store.rs` | Portable/sandbox-safe settings persistence and real-time hotkey conflict detector. | `SettingsStore, SettingsSnapshot, StorageMode, HotkeyConflict, detect_hotkey_conflicts()` | UI-Thread config read/write (small atomic JSON file). |
| `ui_host/gpui_shell/crates/coop_shell/src/shell_view.rs` | Main 1120x740 GPUI shell view coordinating routes, 16 locales, IPC, and settings. | `CoopShellView::new(), new_with_config(), Render impl for CoopShellView` | UI-Thread (GPUI Entity<CoopShellView>); schedules VSync frames only when spring active. |
| `ui_host/gpui_shell/crates/coop_shell/src/shell_view_tests.rs` | Test shell keyboard handling and grouped sidebar geometry. | `cargo test -p coop_gpui_shell` | Rust unit test thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/spring.rs` | 120Hz VSync on-demand sleeping spring solver with reduced-motion support. | `Spring1D, NavElasticIndicator` | UI-Thread driven via window.on_next_frame only while !is_settled(). |
| `ui_host/gpui_shell/crates/coop_shell/src/standby.rs` | Keep host-owned GPUI windows resident without activating them. | `configure, prepare_window, install_close_handler, dismiss, reveal` | UI thread only. Resident windows hide synchronously on close. |
| `ui_host/gpui_shell/crates/coop_shell/src/tests.rs` | Unit tests for N-03: 4 themes, 32-key tool-map, 16 locales, IPC v1, sandbox, conflicts. | `cargo test --manifest-path ui_host/gpui_shell/Cargo.toml` | Standard Rust test threads. |
| `ui_host/gpui_shell/crates/coop_shell/src/theme.rs` | Orthogonal Clay/Blue x Light/Dark/System theme token system. | `CoopThemeTokens::resolve(), apply_gpui_theme()` | Pure token structs are Send+Sync; apply_gpui_theme runs on UI-Thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/typography.rs` | Typography ramp, strict 400/600 weight policy, and DirectWrite font resolution. | `TYPE_*, WEIGHT_*, tabular_num_features(), resolve_ui_font_family()` | Pure constants + cached OnceLock font resolution (Send+Sync). |
| `ui_host/gpui_shell/crates/coop_shell/src/win32_host.rs` | Win32 DWM Mica, dark mode, reduced-motion, RAM, and DXGI/WARP probes. | `detect_system_dark_mode(), is_reduced_motion_enabled(), apply_mica_backdrop()` | UI-Thread / startup probe; never mutates registry, services, or external PIDs. |
| `ui_host/gpui_shell/crates/coop_shell/src/win32_shell_ops.rs` | Shared Win32 ShellExecuteExW (no-UI), working-set trim, and dual-format clipboard helpers. | `shell_execute_open_no_ui(), trim_working_set(), write_clipboard_text_and_html()` | Clipboard requires an active UI window. Working-set trim can run on any thread. |

#### `ui_host/gpui_shell/crates/coop_shell/src/primitives`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `ui_host/gpui_shell/crates/coop_shell/src/primitives/button.rs` | Zero-glow 3D tactile buttons, monospace nowrap keycaps, and auto-sizing shortcut buttons. | `coop_button(), coop_keycap(), coop_shortcut_button(), measure_shortcut_button_min_width_px()` | UI-Thread GPUI render pass; measurement helpers are pure functions. |
| `ui_host/gpui_shell/crates/coop_shell/src/primitives/list.rs` | Single-layer rounded-clipped inset list and GPUI uniform_list virtual scroll shell. | `coop_clipped_list_container(), coop_list_row(), coop_inset_divider(), coop_virtual_list_shell()` | UI-Thread GPUI render pass. |
| `ui_host/gpui_shell/crates/coop_shell/src/primitives/mod.rs` | Module root for Co-op Tools GPUI UI primitives. | `Re-exports button, keycap, switch, inset list, and virtual list primitives` | UI-Thread GPUI render pass; measurement helpers are pure Send+Sync. |
| `ui_host/gpui_shell/crates/coop_shell/src/primitives/switch.rs` | 40x20 tactile toggle switch with hover expand and active press elongation. | `coop_switch(), SWITCH_WIDTH_PX, SWITCH_HEIGHT_PX` | UI-Thread GPUI render pass. |

#### `ui_host/gpui_shell/crates/coop_shell/src/views`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard.rs` | Alt+V virtual-scroll clipboard drawer and embedded text expander GPUI view. | `ClipboardDrawerView, open_clipboard(), AuxiliarySurfaceView impl for ClipboardDrawer` | UI-Thread GPUI render/events; Kernel.v1 and Clipboard.v1 reply pipes run off UI thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_client.rs` | Clipboard & TextExpander IPC protocol client, reply pipe reader, and Win32 NOACTIVATE helper. | `ClipboardEntry, ClipboardPageResponse, TextExpanderRule, read_clipboard_reply_pipe, apply_noactivate_style` | Reply pipe I/O runs on background threads only; never blocks UI thread or logs clipboard bodies. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_fields.rs` | IME-backed text fields and shared caption button for auxiliary views. | `Field::new, Field::sync, Field::element, close_button` | All field updates run on the GPUI window thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_glass.rs` | Clipboard drawer composition and translucent fallback. | `configure_window, drawer_tint` | UI thread, no native calls or foreground changes. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_i18n.rs` | 16-locale localization and clean status formatting for Clipboard & TextExpander drawer. | `text(), format_status(), format_relative_age_i18n(), format_queue_bar(), ClipboardStatus` | Pure read-only lookup functions safe on any thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_media.rs` | Bounded GPU RenderImage LRU cache, PNG validator, thumb scheduler, and row text/path formatters. | `LruImageCache, DetailThumbScheduler, decode_png_to_render_image(), clean_body_preview(), split_file_summary()` | PNG decode runs on background executor; LruImageCache and DetailThumbScheduler live on UI-Thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_panels.rs` | Clipboard row card and embedded TextExpander phrase editor sub-panels. | `render_clipboard_row(), ClipboardDrawerView::render_phrases_tab()` | UI-Thread GPUI render pass; dispatches commands through ClipboardDrawerView helpers. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_preview.rs` | Collapsible 124px/28px bottom preview bay for text, HD image, and file clipboard entries. | `ClipboardDrawerView::render_preview_bay()` | UI-Thread GPUI render pass only; async op:"detail" fetches live in clipboard_requests.rs. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_render.rs` | Render the clipboard drawer header, history toolbar, virtual list and status bar. | `ClipboardDrawerView::render_header, render_history_toolbar, render_history_tab, impl Render` | UI-Thread GPUI render pass and event callbacks. Requests run through the drawer helpers. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_requests.rs` | Debounce clipboard searches and serialize history/rules reads. | `ClipboardDrawerView::fetch_page, fetch_rules, fetch_preview, dispatch_cmd` | GPUI owns revisions and timers. Background executor drains acknowledged pipes. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/home.rs` | Time-of-day dashboard with two live vector scenes. | `render_home_page` | GPUI UI thread only. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/mod.rs` | Root module for GPUI shell views and frozen N-04/N-05 subview integration hooks. | `AuxiliarySurfaceKind, SharedShellContext, AuxiliarySurfaceView, localized_tool_* helpers` | UI-Thread GPUI views; SharedShellContext is Clone+Send+Sync ready. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/module_pages.rs` | Segmented workbenches and live module options. | `render_module_page` | GPUI UI thread only. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/nav.rs` | Main shell caption, grouped navigation, module status and search overlay. | `render_titlebar, render_sidebar and render_command_palette` | UI thread. Windows handles caption hits and snap layouts. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/ocr.rs` | Translucent dual-pane OCR Workbench GPUI view with live scanline, box highlight, markdown & translation. | `OcrView, open_ocr(), AuxiliarySurfaceView impl for AuxiliarySurfaceKind::Ocr` | UI-Thread GPUI render/events; Kernel.v1 IPC and directory watcher run off UI thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/ocr_i18n.rs` | 16-locale localization and clean user-facing copy for the OCR Workbench. | `text(), format_status(), OcrText, OcrStatus, window_title()` | Pure read-only lookup functions safe on any thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/ocr_lease.rs` | Keep a screenshot readable while the OCR workbench uses its path. | `borrow_screenshot` | UI thread, nonblocking lock acquisition. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/ocr_model.rs` | Pure geometry, state, offline-lock, and outbound-consent helpers for OCR Workbench. | `StageRect, ProjectedBox, project_blocks_into_stage(), is_offline_locked(), PendingOutboundConsent` | Pure Send+Sync helpers safe on any thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/ocr_panels.rs` | Header, left image canvas (scanline + box highlights), right pane & outbound consent modal for OcrView. | `OcrView::render_header(), render_left_canvas(), render_right_pane(), render_outbound_consent_modal()` | UI-Thread GPUI render pass only. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/quicklook.rs` | Spacebar multi-format QuickLook GPUI preview window with virtualized content & IPC actions. | `QuickLookView, open_quicklook(), open_quicklook_for_path(), AuxiliarySurfaceView impl` | UI-Thread GPUI render/events; file reading & decoding execute on background threads. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/quicklook_i18n.rs` | Standalone localization table for QuickLook preview window across 16 locales + RTL. | `QuickLookStatus, header/body/action/status/error text helpers backed by I18nCatalog` | Pure read-only helpers invoked on UI-Thread render pass (Send+Sync safe). |
| `ui_host/gpui_shell/crates/coop_shell/src/views/quicklook_preview.rs` | Bounded multi-format file preview decoder for Spacebar QuickLook (code/md/json/csv/img/hex). | `QuickLookDocument, PreviewContent, MarkdownBlock, load_quicklook_document()` | Safe to execute on background worker threads; output structs are Send+Sync. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/search.rs` | Win11 minimalist Acrylic Omni Search view with real Input/IME, async HD icons, <10ms expand. | `OmniSearchView, open_search(), AuxiliarySurfaceView impl for AuxiliarySurfaceKind::OmniSearch` | UI-Thread GPUI render/events; pipe, filesystem, IPHelper, and SHGetFileInfoW run off UI thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/search_command_tests.rs` | Independent frozen command-to-destination oracle and adversarial wire tests. | `cargo test --lib views::search::commands::tests` | Offline single-threaded unit tests. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/search_commands.rs` | Static Windows launch allowlist and trusted bilingual titles for Search.v1. | `resolve and open, called only from the search view for an explicit user action` | Pure lookup on search worker. User activation on UI thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/search_engine.rs` | Omni Search engine: Search.v1 pipe client, 6-category order, no-service fallback, :port/:kill. | `SearchCategory, CategoryOrder, SearchServiceStatus, SearchEngine, PortProcessEntry` | Pipe I/O and filesystem/IPHelper queries run on background worker threads; models Send+Sync. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/search_i18n.rs` | Standalone localization table for Omni Search view across all 16 locales + RTL. | `SearchStatus, localized category/placeholder/action/status helpers via I18nCatalog` | Pure read-only helpers invoked on UI-Thread render pass (Send+Sync safe). |
| `ui_host/gpui_shell/crates/coop_shell/src/views/search_icons.rs` | Async-friendly Win32 SHGetFileInfoW HD file/folder icon extractor & PNG encoder. | `icon_cache_key(), extract_file_icon_png(), load_file_icon_image()` | Background worker threads only; never called synchronously on UI render pass. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/search_ports.rs` | Read-only Win32 TCP/UDP port table & Toolhelp32 process snapshot with critical whitelist. | `is_protected_process(), PortBinding, PortProcessEntry, query_live_ports_and_processes()` | Background worker threads only; returned structs are Send+Sync. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/search_render.rs` | Acrylic palette, category drag chip, and GPUI render passes for OmniSearchView. | `OmniSearchView::render_input_bar, render_pivot_strip, render_results_list, impl Render` | UI-Thread GPUI render pass only; never performs blocking I/O or OS queries. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/search_session.rs` | Pure cold-build requery scheduler, stale-result guard, and Space/arrow safety controller. | `ColdRequeryController, ColdTickAction, NavAndPreviewGuard, SpaceDecision` | UI-Thread state updates; headless unit-testable without GPUI window context. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/search_tests.rs` | Offline sandbox unit tests for NU02 Omni Search (58px compact, <10ms, icons, HU01 wire). | `cargo test --offline --locked -j 1 -- views::search::tests` | Single-threaded / offline cargo test harness. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/settings.rs` | Settings page covering orthogonal dual theme, 16 locales, privacy, integration and hotkeys. | `CoopShellView::render_settings_page()` | UI-Thread GPUI render pass. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/settings_sections.rs` | Runtime preferences, integration and hotkey rows. | `render_settings_integration_card and render_settings_hotkeys_card` | GPUI UI thread only. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/superpanel.rs` | Long-right-click contextual SuperPanel GPUI floating Bento launcher. | `SuperPanelView, open_superpanel(), AuxiliarySurfaceView impl for SuperPanel` | UI-Thread GPUI render/events; IPC runs on KernelIpcClient worker thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/superpanel_i18n.rs` | 16-locale localization and clean status formatting for the contextual SuperPanel view. | `context_label(), action_title(), action_subtitle(), format_status(), SuperPanelStatus` | Pure read-only lookup functions safe on any thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/superpanel_model.rs` | Foreground context detection, contextual action registry, and pin store for SuperPanel. | `ForegroundContextKind, ForegroundSnapshot, SuperPanelAction, PinnedSuperActions, actions_for_context` | Probe and pin I/O safe on any thread; zero external process mutation or clipboard sniffing. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/todo.rs` | Native To Do and offline .ctpack backup/sync GPUI window backed by ToolId::TodoSync (28). | `TodoWindowView, open_todo(), AuxiliarySurfaceView impl for AuxiliarySurfaceKind::TodoWindow` | UI-Thread GPUI render/events; Kernel.v1 and Todo.Reply named pipes execute off UI thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/todo_client.rs` | TodoSync (ToolId 28) IPC protocol models, JSON builders, and SID reply pipe server. | `TodoTaskItem, TodoListResponse, TodoStatsResponse, TodoReplyServer, build_todo_*_payload` | Reply pipe wait/read runs on background threads only; models are Send+Sync. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/todo_i18n.rs` | 16-locale localization and clean status formatting for the To Do auxiliary view. | `todo_text(), format_todo_status(), format_pack_summary(), TodoStatus, TodoKey` | Pure read-only lookup functions safe on any thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/translator.rs` | Standalone multi-engine concurrent translator and OCR/in-place overlay GPUI window. | `TranslatorWindowView, open_translator(), AuxiliarySurfaceView impl for TranslatorWindow` | UI-Thread GPUI render/events; Kernel.v1 IPC and Win32 directory watcher run off UI thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/translator_client.rs` | OCR (12) and Translate (13) IPC payloads, directory-watch result reader, and settings URI guard. | `OcrTranslateResult, EngineTranslation, OcrBlock, JobWatcher, build_text_translate_payload, open_region_settings` | Directory change watcher runs on background threads only; zero UI blocking or network I/O here. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/translator_i18n.rs` | 16-locale localization and clean status formatting for the Translator/OCR view. | `text(), format_status(), engine_display_name(), TranslatorStatus, TranslatorText` | Pure read-only lookup functions safe on any thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/tray.rs` | Bento Tray quick menu with Awake, Night Dimmer, Audio/Mic, Color Picker, and tool dock. | `TrayBentoView, open_tray(), TrayActionState, build_dev_inspector_command()` | UI-Thread GPUI render/events; IPC runs on KernelIpcClient dedicated worker thread. |
| `ui_host/gpui_shell/crates/coop_shell/src/views/tray_i18n.rs` | Standalone 16-locale localization table for Tray Bento view with RTL Arabic support. | `TrayActionKind, TrayStatus, tray copy helpers consuming shared I18nCatalog` | Pure read-only helpers invoked on UI-Thread render pass (Send+Sync safe). |

#### `ui_host/gpui_shell/patches`

下级目录包括 `gpui-pre-windows`。

#### `ui_host/gpui_shell/patches/gpui-pre-windows`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `ui_host/gpui_shell/patches/gpui-pre-windows/Cargo.toml` | Pin the patched GPUI Windows frame source for the shell. | `Cargo library gpui_windows via lib.rs and build.rs` | Cargo build process, UI thread and on-demand VSync worker. |
| `ui_host/gpui_shell/patches/gpui-pre-windows/LICENSE-APACHE` |  文件 | — | — |
| `ui_host/gpui_shell/patches/gpui-pre-windows/README.md` | 目录使用说明 | — | — |
| `ui_host/gpui_shell/patches/gpui-pre-windows/build.rs` | Apply the local Windows frame patch to verified upstream sources. | `Cargo build script for the offline GPUI Windows backend` | One build process, no background tasks. |
| `ui_host/gpui_shell/patches/gpui-pre-windows/frames.patch` | .patch 文件 | — | — |
| `ui_host/gpui_shell/patches/gpui-pre-windows/lib.rs` | Expose the pinned GPUI Windows backend with demand-driven frames. | `Same library name and public API as gpui-pre-windows 0.3.16` | Application UI thread and on-demand VSync worker. |
| `ui_host/gpui_shell/patches/gpui-pre-windows/prepare.py` | Rebuild the patched Windows backend from the pinned Apache-2.0 archive. | `Invoked by build.rs using the project's offline Cargo cache` | Single Cargo build script, no network. |

#### `ui_host/photo_viewer`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `ui_host/photo_viewer/CMakeLists.txt` | Build CoopTools_PhotoViewer.exe standalone or in root CMake. | `CoopTools_PhotoViewer, coop_photo_viewer_tests` | build time only. |
| `ui_host/photo_viewer/photo_viewer.manifest` | Windows 应用清单 | — | — |
| `ui_host/photo_viewer/photo_viewer.rc` | Windows 资源脚本 | — | — |

#### `ui_host/photo_viewer/src`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `ui_host/photo_viewer/src/decoder_anim.cpp` | Implements GIF (WIC anim), WebP (libwebp), APNG and SVG/SVGZ decoders. | `decoder_anim.h functions` | safe on worker threads; D2D SVG uses isolated per-call target. |
| `ui_host/photo_viewer/src/decoder_anim.h` | Animated GIF/WebP/APNG and SVG/SVGZ decoders. | `is_animated_png_file, decode_gif_file, decode_webp_file, decode_apng_file, decode_svg_file` | safe on any worker thread (D2D SVG uses isolated WARP/D3D device). |
| `ui_host/photo_viewer/src/decoder_common.cpp` | Implements safe allocation, zero-lock I/O and downscaling. | `decoder_common.h functions` | thread-safe stateless helpers. |
| `ui_host/photo_viewer/src/decoder_common.h` | Shared safe buffer, I/O, downscale, panorama and zlib helpers. | `decoder helper functions in coop::viewer` | pure stateless helpers, safe on any worker thread. |
| `ui_host/photo_viewer/src/decoder_dispatch.cpp` | Polymorphic decode dispatch, thumbnail and clipboard export. | `decoder_dispatch.h functions` | decode_* worker-safe; copy_frame_to_clipboard UI-thread. |
| `ui_host/photo_viewer/src/decoder_dispatch.h` | Polymorphic image decode dispatcher, thumbnail and clipboard export. | `decode_image_file, decode_thumbnail, copy_frame_to_clipboard` | decode_* safe on worker threads; copy_frame_to_clipboard UI thread. |
| `ui_host/photo_viewer/src/decoder_extra.cpp` | Pure C++20 QOI, TGA, PNM, RGB DDS and BMP fallback decoders. | `decoder_extra.h functions` | safe on any worker thread. |
| `ui_host/photo_viewer/src/decoder_extra.h` | Pure C++20 decoders for QOI, TGA, PNM, RGB DDS and BMP fallback. | `decode_qoi, decode_tga, decode_pnm, decode_bmp_fallback` | safe on any worker thread. |
| `ui_host/photo_viewer/src/decoder_psd.cpp` | Implements PSD/PSB composite decode and 0x040C/0x0409 fallback. | `decode_psd_bytes, decode_psd_file` | safe on any worker thread (COM/Shell fallback only if opted in). |
| `ui_host/photo_viewer/src/decoder_psd.h` | Native PSD/PSB decoder with PackBits RLE, ZIP and thumbnail fallback. | `decode_psd_bytes, decode_psd_file` | safe on any worker thread. |
| `ui_host/photo_viewer/src/decoder_wic.cpp` | Thread-local WIC factory, EXIF parser and missing-codec fallback. | `decoder_wic.h functions` | thread-local COM/WIC lifecycle; releases COM before CoUninitialize. |
| `ui_host/photo_viewer/src/decoder_wic.h` | WIC decoder, EXIF reader and missing-codec fallback chain. | `decode_wic_file, decode_wic_bytes, decode_wic_thumbnail` | safe on any worker thread via thread-local RAII COM/WIC context. |
| `ui_host/photo_viewer/src/main.cpp` | Entry point for CoopTools_PhotoViewer.exe and CLI probe mode. | `wWinMain` | UI-Thread. |
| `ui_host/photo_viewer/src/viewer_app.cpp` | Implements DeadlineWaker and ViewerApp window lifecycle. | `ViewerApp::run` | UI-Thread owns window & state; DeadlineWaker sleeps when idle. |
| `ui_host/photo_viewer/src/viewer_app.h` | Event-driven Win32 PhotoViewer app controller (zero WM_TIMER). | `ViewerApp::run` | UI-Thread owns HWND, D2D renderer and state; worker pool & waker post back. |
| `ui_host/photo_viewer/src/viewer_cache.cpp` | Implements bounded LRU caches and zero-busy-wait decode pool. | `ViewerDecodePool methods` | mutex-protected cache & queues; PostMessageW notifies UI thread. |
| `ui_host/photo_viewer/src/viewer_cache.h` | Bounded LRU image/thumbnail cache and 2-worker decode pool. | `ViewerDecodePool` | UI posts jobs; worker pool decodes and posts WM_APP messages back. |
| `ui_host/photo_viewer/src/viewer_constants.h` | Immutable constants, safety caps, extensions and SVG paths. | `coop::viewer constants namespace` | pure constexpr, safe on any thread. |
| `ui_host/photo_viewer/src/viewer_folder.cpp` | Implements sibling scanning, natural sort and UTF conversion. | `functions declared in viewer_folder.h` | thread-safe stateless helpers. |
| `ui_host/photo_viewer/src/viewer_folder.h` | Sibling image discovery, natural sorting and path normalization. | `is_supported_image_path, normalize_full_path, scan_sibling_images` | safe on any worker or UI thread; pure Win32/STL. |
| `ui_host/photo_viewer/src/viewer_ipc.cpp` | Implements CommandBus Kernel.v1 client and single-instance forward. | `viewer_ipc.h functions` | safe on worker or UI thread (bounded pipe timeout). |
| `ui_host/photo_viewer/src/viewer_ipc.h` | CommandBus IPC client (OCR/Pin) and single-instance WM_COPYDATA. | `send_command_bus_ocr, send_command_bus_pin, try_forward_to_existing` | pipe I/O runs synchronously with short timeouts on a detached-free helper. |
| `ui_host/photo_viewer/src/viewer_layout.cpp` | Implements dynamic nowrap pill layout and hit testing. | `compute_viewer_layout, hit_test_viewer_ui` | UI-Thread (uses DirectWrite via coop::ui_d2d::MeasureDynamicPill). |
| `ui_host/photo_viewer/src/viewer_layout.h` | Adaptive nowrap floating HUD layout and hit testing. | `compute_viewer_layout, hit_test_viewer_ui` | UI-Thread (DirectWrite measurement via coop::ui_d2d). |
| `ui_host/photo_viewer/src/viewer_math.h` | Frame-rate independent damping physics and viewport geometry. | `coop::viewer math helpers` | pure stateless math, safe on any thread. |
| `ui_host/photo_viewer/src/viewer_renderer.cpp` | Direct2D rendering of canvas, 360 panorama, shadows and HUD. | `ViewerRenderer::render` | UI-Thread only. |
| `ui_host/photo_viewer/src/viewer_renderer.h` | Direct2D 1.3 renderer with Clay/Blue x Light/Dark themes and SVG icons. | `ViewerRenderer, RenderFrameState` | UI-Thread only (owns CompositionHost, D2D bitmaps and SvgIconCache). |
| `ui_host/photo_viewer/src/viewer_types.h` | Core data types, decode results, actions and CLI options. | `coop::viewer domain types` | value types are safe to move between worker and UI threads. |

#### `ui_host/photo_viewer/tests`

| 文件 | 职责 | 入口或标识 | 线程 |
|---|---|---|---|
| `ui_host/photo_viewer/tests/photo_viewer_tests.cpp` | Comprehensive C++20 unit and subprocess tests for PhotoViewer. | `main` | main thread test runner; spawns isolated viewer subprocesses. |

<!-- END FILES -->
## 3. 线程亲和性与内存归属表

### 3.0 跨进程资源与故障定位

| 排查场景 | 入口及资源归属 |
|---|---|
| 截图黑屏或首帧闪烁 | `modules/capture_snip/src/Backend.cpp` 的输出采集和 `Backend.h` 的 `nonBlackFrame` 检查 8×8 样点，失败回退 GDI。沿 `Overlay.cpp` 的隐藏态首绘、绘制结果和显窗顺序排查。 |
| 截图后句柄持续增长 | `modules/capture_snip/tests/DesktopStress.h` 的 `run` 计量独立进程，另需核对实际宿主每次复制和关闭后的 ALPC、GDI、USER、总句柄。独立进程不能证明整机通过。 |
| 粘贴丢焦或卡键 | `libs/platform_win/src/platform_win.cpp` 的 `FocusSnapshot` 与 `HeldKeyLedger` 负责焦点快照和按键释放，编辑区选择读取与和弦注入见 `paste_detail.h`。 |
| 热键或偏好未生效 | `apps/coop_tools_host/settings.cpp` 监听 `runtime_settings.json`，重读失败保留有效配置。继续核查 `hotkeys.cpp` 的工具启用过滤和用户绑定。 |
| 原生预览或 PDF 搜索缺字 | `modules/search_omni/src/quicklook.cpp` 的 `quickLook` 处理原生预览，`pdf_text.h` 的 `pdf::extract` 提供有限文本流回退。GPUI 空格键另查搜索视图。 |

| 组件 | 线程亲和 | 内存/资源归属 |
|---|---|---|
| `coop::foundation` 基础类型（Result、UniqueHandle、StringPool、队列） | 调用方线程受限；SPSC/MPMC 跨线程 | RAII 释放；StringPool 视图随池销毁失效；队列元素需 trivially copyable |
| `CrashCapture` | 安装一次（进程启动）；DbgHelp 调用独占 | 进程生命周期，目标目录由调用方提供，本地落盘不上传 |
| `probe()` / `long_path` | 任意线程 | 返回值语义，无共享状态 |
| `CompositionHost` | UI 线程 | 拥有 COM 设备资源；`generation` 变化时绘制回调重建设备资源；裸 HWND 借用 |
| `VSyncClock` | 内部工作线程 + 调用方 request/cancel | 析构停线程；仅按需唤醒，空闲零工作 |
| `HookBus` | 启动/停止/销毁必须在同一消息泵线程；钩子回调零分配 | 拥有 HHOOK；`SpscQueue<InputEvent,4096>` 固定容量，溢出记 dropped；回调状态须先停生产者再释放 |
| `create_user_pipe` / `open_user_pipe` | 调用方驱动 I/O | 返回 `UniqueHandle`，当前用户 SID DACL，客户端 SECURITY_IDENTIFICATION |
| `rust_content` 内核 | Worker 线程，无可变共享文档状态 | 缓冲同步借用、调用方持有存储；正则句柄由 `coop_rs_regex_free` 释放 |
| `libs/ui_d2d` 令牌/图标/避让求解 | 纯只读值类型，任意线程 | 静态只读内存，视图进程生命周期有效 |
| `SvgPathGeometry` / `NoiseBrush` / `DynamicPillLayout` | UI 线程（Direct2D/DirectWrite 资源亲和） | 拥有 ComPtr 几何/画刷；设备丢失需 Reset |
| `IToolModule` / `CommandBus` | UI 线程同步调用；Hook/Worker 先投递到 UI | 总线按 ToolId 槽位独占模块所有权；回调中禁止改注册表，同 ID 重入返回 Busy；OnSummon 的 payload 仅借用至返回 |
| `KernelIpc` / `gpui_ipc.rs` | 分发在 UI 线程，帧检查任意线程 | 缓冲仅在调用期间借用，不保留视图 |
| GPUI 外壳 `coop_shell`（含 views/*、host_events、kernel_ipc、pipe、i18n、settings_store） | UI 线程（GPUI 主循环）；纯令牌/弹簧数学/i18n/设置快照为 Send+Sync；`host_events` 独立于内核 worker 接收 | Entity 拥有主题、开关、弹簧与面板状态；仅弹簧未收敛时调度下一帧，管道/监视器为 RAII 句柄 |
| `apps/coop_tools_host`（Kernel/Shell/Hotkeys） | UI 消息泵；Kernel/Shell 各带私有管道 worker 线程；键盘回调零分配不调用模块 | 服务对象长于其 worker；`Hotkeys` 安装线程独占 HHOOK/RegisterHotKey；绑定与 `held_` 固定小数组 |
| `modules/search_omni` | UI 线程接 CommandBus，每工具用私有工作线程；`Engine::run` 校验执行 | 作用域句柄与复制后的请求数据；每工具最新请求调度，旧请求可取消 |
| `modules/capture_pin` | Host UI 线程 + 自有 120Hz 滚轮缓动窗口消息 | 模块实例自管贴图表面、GIF 帧与冷存储槽；随模块销毁释放 |
| `modules/capture_scroll` | Host UI 控制器 + 工作线程抓屏拼接 | 有界 BGRA 磁盘暂存，避免整幅内存画布 |
| `modules/capture_snip` | UI 线程浮层/标注文档；抓屏后端在独立线程，WGC 自由线程 | 会话级资源；不可变预览供导出与剪贴板共享；随会话结束释放 |
| `modules/capture_studio` | UI 线程 HUD/编辑；采集与导出在媒体线程 | 录制会话拥有 FFmpeg 缓存与 WASAPI；测试可注入提供者；退出后释放显存 |
| `modules/ocr_translate` | UI-Thread 接命令，识别/翻译作业异步；结果交接 | 请求作用域值与 RAII 资源；可注入 HTTPS 边界 |
| `modules/clipboard_input` | Host UI + 私有回复管道服务端；剪贴板监听与展开器 | CommandBus 拥有两个适配器；SQLite 持久化崩溃原子；隐私格式不落盘 |
| `modules/window_gesture` | UI-Thread 处理动作，专用钩子泵执行 Hook-NoAlloc 策略；Lua 每请求独立状态；`CoopTools_KeyGuard` 为同目录伴随进程经私有管道继承句柄 | 固定尺寸输入策略；领域私有资源，仅 register.h 对外 |
| `modules/file_dialog` | UI 线程；对话框/Explorer 跟踪按需触发，零常驻 | CommandBus 拥有模块实例，失败原子回滚；路径记忆支持便携/沙盒 I/O |
| `modules/present_assist` | UI 线程（D2D 浮层/覆盖层，零 WM_TIMER）；状态机纯逻辑 | CommandBus 拥有实例；放大镜与浮层资源随会话释放 |
| `modules/todo_sync` | UI 线程同步处理离线命令。`ManualPackSync` 约定仅供显式 CLI 阻塞调用，避开 UI 和 MCP | CommandBus 拥有实例；便携/AppData 双模原子文件 I/O；AES-256-GCM+DPAPI 密钥 |
| `modules/dev_inspector` | UI 线程；D2D 瞬态 HUD；电源请求与音频更新事务化 | 模块作用域，无持久数据；禁杀系统关键进程；暗屏排除捕获 |
| `ui_host/photo_viewer` | UI-Thread 窗口/渲染；解码池为后台线程零忙等；目录扫描/缓存 | RAII `ViewerApp`；有界 LRU 缓存与解码池；单实例转发；零注册表写入 |
| `apps/coop_tools_cli` / `apps/coop_tools_search_svc` | CLI 主线程同步 + 管道交换；搜索服务控制台进程等待关闭事件 | 零系统注册；CLI 策略拦截私密路径；服务仅按需启停 |

## 4. CommandBus 跨模块事件与全局快捷键索引

### 4.1 事件与生命周期

宿主在 UI 线程调用 `CommandBus::Register`，`OnRegister` 成功后槽位可见。Hook-NoAlloc 回调只记录或投递事件，Worker-Pool 返回 UI 线程后再操作总线。跨进程帧采用 20 字节小端头，Summon 正文最多 1 MiB，不允许内嵌 NUL。异步使用须先复制，ACK 仅报告本次分发结果。

| 事件 | 载荷 | 语义 |
|---|---|---|
| `Summon` | ToolId + UTF-8 payload（借用至返回） | 召唤工具；同 ID 重入返回 Busy |
| `Dismiss` | ToolId | 关闭工具；幂等 |
| `TrimMemory` | TrimLevel（Idle/Pressure/Critical） | 广播至全部已注册模块，回收内存 |
| `PowerStateChange` | PowerState（Normal/BatterySaver/Suspend/Resume） | 广播省电/挂起/恢复 |
| `Status` 返回码 | Ok/InvalidArgument/AlreadyRegistered/NotRegistered/Busy/Unsupported/Failed | 同步调用结果 |

### 4.2 工具键与注册入口

编号与目录归属取自 `include/coop/ToolId.h`。`CliMcp` 归类在搜索域，实际由宿主 `register_apps` 注册，只接受空载荷或 `--help`。`PhotoViewer` 同由宿主注册，要求 UTF-8 绝对路径。其余项按域定位 `Register`。

<!-- BEGIN COMMANDS -->

| ID | ToolId | 字符串键 | 目录归属（kTools） | 注册实现 |
|---:|---|---|---|---|
| 1 | `FileSearch` | `file_search` | `search_omni` | `modules/search_omni/src/module.cpp` |
| 2 | `ContentSearch` | `content_search` | `search_omni` | `modules/search_omni/src/module.cpp` |
| 3 | `Launcher` | `launcher` | `search_omni` | `modules/search_omni/src/module.cpp` |
| 4 | `DialogJump` | `dialog_jump` | `file_dialog` | `modules/file_dialog/src/module.cpp` |
| 5 | `QuickLook` | `quick_look` | `search_omni` | `modules/search_omni/src/module.cpp` |
| 6 | `CliMcp` | `cli_mcp` | `search_omni` | `apps/coop_tools_host/launch.cpp` |
| 7 | `Snip` | `snip` | `capture_snip` | `modules/capture_snip/src/Register.cpp` |
| 8 | `Annotation` | `annotation` | `capture_snip` | `modules/capture_snip/src/Register.cpp` |
| 9 | `ScrollCapture` | `scroll_capture` | `capture_scroll` | `modules/capture_scroll/src/Scroll.cpp` |
| 10 | `Pin` | `pin` | `capture_pin` | `modules/capture_pin/src/Pin.cpp` |
| 11 | `PinGroups` | `pin_groups` | `capture_pin` | `modules/capture_pin/src/Pin.cpp` |
| 12 | `Ocr` | `ocr` | `ocr_translate` | `modules/ocr_translate/src/register.cpp` |
| 13 | `Translate` | `translate` | `ocr_translate` | `modules/ocr_translate/src/register.cpp` |
| 14 | `Recorder` | `recorder` | `capture_studio` | `modules/capture_studio/src/studio.cpp` |
| 15 | `AutoZoom` | `auto_zoom` | `capture_studio` | `modules/capture_studio/src/studio.cpp` |
| 16 | `Spotlight` | `spotlight` | `present_assist` | `modules/present_assist/src/module.cpp` |
| 17 | `Keycast` | `keycast` | `present_assist` | `modules/present_assist/src/module.cpp` |
| 18 | `MouseGesture` | `mouse_gesture` | `window_gesture` | `modules/window_gesture/src/domain.cpp` |
| 19 | `LuaAutomation` | `lua_automation` | `window_gesture` | `modules/window_gesture/src/domain.cpp` |
| 20 | `Clipboard` | `clipboard` | `clipboard_input` | `modules/clipboard_input/src/module.cpp` |
| 21 | `TextExpander` | `text_expander` | `clipboard_input` | `modules/clipboard_input/src/module.cpp` |
| 22 | `KeyboardRemap` | `keyboard_remap` | `window_gesture` | `modules/window_gesture/src/domain.cpp` |
| 23 | `SnapZones` | `snap_zones` | `window_gesture` | `modules/window_gesture/src/domain.cpp` |
| 24 | `Workspaces` | `workspaces` | `window_gesture` | `modules/window_gesture/src/domain.cpp` |
| 25 | `AltTab` | `alt_tab` | `window_gesture` | `modules/window_gesture/src/domain.cpp` |
| 26 | `PhotoViewer` | `photo_viewer` | `photo_viewer` | `apps/coop_tools_host/launch.cpp` |
| 27 | `FileLocksmith` | `file_locksmith` | `file_dialog` | `modules/file_dialog/src/module.cpp` |
| 28 | `TodoSync` | `todo_sync` | `todo_sync` | `modules/todo_sync/src/module.cpp` |
| 29 | `ColorPicker` | `color_picker` | `dev_inspector` | `modules/dev_inspector/src/module.cpp` |
| 30 | `PortProcessKiller` | `port_process_killer` | `dev_inspector` | `modules/dev_inspector/src/module.cpp` |
| 31 | `AwakeNightDimmer` | `awake_night_dimmer` | `dev_inspector` | `modules/dev_inspector/src/module.cpp` |
| 32 | `AudioCleanPaste` | `audio_clean_paste` | `dev_inspector` | `modules/dev_inspector/src/module.cpp` |

<!-- END COMMANDS -->

### 4.3 跨进程/跨语言 IPC、C ABI 契约与共享配置所有权总表

#### 4.3.1 IPC 命名管道与 C ABI 通信矩阵（零 TCP/UDP 网络监听端口）

| 通道 / ABI 名称 | 协议形态与安全描述符 | 服务端（宿主/提供方） | 客户端（调用方） | 核心语义与超时上界 |
|---|---|---|---|---|
| `CoopTools.Kernel.v1` | 20B 小端头 + `<=1 MiB` UTF-8；当前用户 SID `SE_DACL_PROTECTED` + `FIRST_PIPE_INSTANCE` + `REJECT_REMOTE_CLIENTS` | `apps/coop_tools_host/ipc.cpp` (`Kernel::run`) | `ui_host/gpui_shell/crates/coop_shell/src/kernel_ipc.rs`、`ui_host/photo_viewer/src/viewer_ipc.cpp` | 分发 `Summon` / `Dismiss` / `TrimMemory` / `PowerStateChange` 至宿主 UI 线程 `CommandBus`（往返限时 5s） |
| `CoopTools.Events.v1.<host_pid>` | 按行 UTF-8 事件流；同上 SID DACL + 双向活体 PID 校验 (`verify_shell`) | `apps/coop_tools_host/ipc.cpp` (`Shell::session`) | `ui_host/gpui_shell/crates/coop_shell/src/host_events.rs` | 宿主向常驻 GPUI 推送 `show <surface>`、`hotkeys live/conflict`、`trim`、`quit` |
| `CoopTools.Search.v1` | 长度前缀二进制/JSON 查询帧；同上 SID DACL + 提权态 `UserContext` 模拟中完整性读 | `modules/search_omni/src/ipc.cpp` (`Broker`) | `ui_host/gpui_shell/crates/coop_shell/src/views/search_engine.rs`、`apps/coop_tools_cli/src/pipe_client.cpp` | 文件秒搜、全文检索、索引就绪状态查询；支持世代取消 |
| `CoopTools.Clipboard.v1.<req>` / `Todo.v1.<req>` | 单请求一次性回复命名管道；同上当前用户 SID DACL + 宿主 PID 核验 | `modules/clipboard_input/src/module.cpp` / GPUI `todo_client.rs` | `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_client.rs` / `modules/todo_sync/src/module.cpp` | 异步回传剪贴板分页/详情及待办操作回执（5s 超时 `CancelIoEx` 排空） |
| `CoopTools_KeyGuard` 匿名管道 | `CreatePipe` + `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` 仅继承读端（不入宿主 Job） | `modules/window_gesture/src/guard.cpp`（写 32B `KeyMask`） | `modules/window_gesture/src/watcher.cpp`（阻塞读） | 宿主异常崩溃导致管道 EOF 时，立即补发残留修饰键/鼠标键释放 |
| `include/coop/RustContentKernel.h` | 纯 C ABI 静态链接（`crates/rust_content/src/ffi.rs`，`catch_unwind` 防跨 FFI unwind） | `crates/rust_content/src/lib.rs` (L3) | `modules/search_omni/src/content.cpp`、`modules/search_omni/src/SearchExpression.cpp` | SIMD 大小写不敏感匹配、编码嗅探、UTF-16 摘要提取、免疫 ReDoS 线性正则 |
| 进程内 `CommandBus` 跨域消息 | `include/coop/PluginSdk.h` UI 线程同步契约（严禁模块横向 `#include` 或私有类名窥探） | 各 L4 模块 `Register(CommandBus&)` | `capture_scroll`/`ocr_translate` -> `Pin`(`place ...`)；`dev_inspector` -> `Clipboard`(`ignore_sequence ...`)；`search_omni` -> `PhotoViewer` | 所有 L4 兄弟模块协作唯一合法通道；CLI 离线包另走 `todo_sync::DispatchLocalJson` |

#### 4.3.2 共享配置与持久化数据读写所有权流转表（单一写者铁律）

| 数据文件（便携模式位于 `data/`） | 唯一合法写者 | 原子写入机制 | 只读订阅者 / 消费者 | 所有权铁律 |
|---|---|---|---|---|
| `settings.json` | GPUI `settings_store.rs` | `.tmp` + `sync_all` + `rename` | GPUI 启动加载；`modules/ocr_translate/src/translate.cpp` 与 `modules/todo_sync/src/manual_sync.cpp` 只读离线锁 | 宿主 `CoopTools.exe` **绝不写** `settings.json` |
| `runtime_settings.json` | GPUI `settings_store.rs` | 同上事务重命名 | 宿主 `apps/coop_tools_host/settings.cpp` (`SettingsWatch` 目录事件驱动) | 外观切换严禁用陈旧 `enabled_tools` 覆写宿主动态开关 |
| `hotkeys.ini` | GPUI `settings_store.rs` | 冲突预检后原子重命名 | 宿主 `apps/coop_tools_host/hotkeys.cpp` (`Hotkeys::install`) | 34 节快捷键用户意图；读取失败保留既有生效绑定 |
| `hotkeys.effective.json` | 宿主 `apps/coop_tools_host/settings.cpp` | `CREATE_NEW` 临时文件 + `MoveFileExW` | GPUI `settings_store.rs` (`reload_hotkeys`) | 宿主唯一发布运行时真实生效/冲突真相，GPUI **绝不回写** `hotkeys.ini` |
| `appearance.txt` / `destroy_ui.flag` / `pure_offline.flag` | GPUI `settings_store.rs` | 原子重命名 / 先立锁后改配置 | 宿主 `apps/coop_tools_host/main.cpp`（转发 `libs/ui_d2d`）、在线翻译与 CLI 同步熔断器 | 离线锁中断优先保持离线（Fail-Closed） |
| `config.json` / `todo.db.json`+`todo.wal.jsonl` | `modules/todo_sync/src/todo_store.cpp` & `pack_service.cpp` | 跨进程锁 + WAL 压实 + `MOVEFILE_WRITE_THROUGH` | `apps/coop_tools_cli/src/policy.cpp`（只读 `config.json`）、GPUI 待办窗 | `safe_config` 硬限文件名，禁止越界覆写 `settings.json` |
| `clipboard.sqlite3` / `file_index.bin` | `modules/clipboard_input/src/store.cpp` / `modules/search_omni/src/fixed_index.cpp` | SQLite WAL (`secure_delete=ON`) / DPAPI 分块加密 + 原子重命名 | 各自模块内部查询工作线程 | 隐私剪贴板格式零落盘；索引绑定当前用户 DPAPI |

### 4.4 34 槽全局快捷键映射与回退策略总表

`apps/coop_tools_host/hotkeys.cpp` 与 `ui_host/gpui_shell/crates/coop_shell/src/hotkeys.rs` (`SECTIONS[34]`) 严格对齐 34 个槽位（32 个 `ToolId` + `dialog_jump.reverse` + `audio_clean_paste.audio`）。全屏独占非系统窗口前台时 `Scope::Silent` 自动让位。

| 槽位 / Section | ToolId | 默认绑定 | 触发方式与冲突回退策略 |
|---|---:|---|---|
| `file_search` / `content_search` / `launcher` | 1 / 2 / 3 | `Alt+Space` / 未绑 / 未绑 | `Alt+Space` 走低级键盘钩子 + `0xE8` 菜单中和，打开 GPUI 秒搜 |
| `dialog_jump` / `dialog_jump.reverse` | 4 / 4(附) | `Ctrl+G` / `Ctrl+Shift+G` | `Scope::Dialog` 仅前台 `#32770` 标准文件对话框内钩子激活 |
| `quick_look` / `cli_mcp` | 5 / 6 | `Space` / 未绑 | `Scope::Explorer` 仅资源管理器/桌面列表无编辑焦点时单按空格预览 |
| `snip` / `annotation` / `scroll_capture` | 7 / 8 / 9 | `F1` / 未绑 / `Alt+Shift+S` | `F1` 优先 `RegisterHotKey`，冲突自动降级低级钩子 |
| `pin` / `pin_groups` | 10 / 11 | `F3` / `Shift+F3` | `F3` 贴图（冲突可降级钩子），`Shift+F3` 贴图组/回收管理 |
| `ocr` / `translate` | 12 / 13 | `Alt+X` / `Alt+T` | `Alt+X` 框选识字；`Alt+T` 读取选区或打开翻译工作台 |
| `recorder` / `auto_zoom` | 14 / 15 | `Alt+R` / `Alt+Shift+R` | 屏幕录制选区与 AutoZoom 智能变焦录制 |
| `spotlight` / `keycast` | 16 / 17 | `Double Ctrl` / `Ctrl+Alt+K` | 默认禁用；启用后双击 `Ctrl`（`<=350ms`）聚光灯，Keycast 密码框零回显 |
| `mouse_gesture` / `lua_automation` | 18 / 19 | 右键拖拽(`domain.cpp`) / 未绑 | 钩子泵驱动 8 方向轨迹与限额 Lua 沙盒；另 `Ctrl+Alt+G` 唤起超级面板 |
| `clipboard` / `text_expander` | 20 / 21 | `Alt+V` / 后缀触发 | `Alt+V` 保焦唤起无激活剪贴板抽屉；短语展开器监听后缀匹配 |
| `keyboard_remap` / `snap_zones` / `workspaces` / `alt_tab` | 22 / 23 / 24 / 25 | `CapsLock`层 / `Shift`拖拽 / `Ctrl+Alt+1..9` / `Alt+Tab` | 均由 `modules/window_gesture/src/domain.cpp` 专用钩子泵按启用位接管 |
| `photo_viewer` / `file_locksmith` / `todo_sync` | 26 / 27 / 28 | 按需调用 / `Ctrl+Alt+U` / `Ctrl+Alt+T` | 标准 `RegisterHotKey`，冲突报 `Fallback::Conflict` 绝不强抢 |
| `color_picker` / `port_process_killer` / `awake_night_dimmer` | 29 / 30 / 31 | `Win+Shift+C` / `Ctrl+Alt+P` / `Ctrl+Alt+A` | 取色冲突自动回退 `Ctrl+Alt+Shift+C` (`PickerChord`)；暗屏默认禁用 |
| `audio_clean_paste` / `audio_clean_paste.audio` | 32 / 32(附) | `Ctrl+Shift+V` / `Ctrl+Alt+M` | `Ctrl+Shift+V` 清洗粘贴（去追踪参数与富文本）；`Ctrl+Alt+M` 音频/麦切换 |

## 5. 人类 & AI 秒级定位排障速查索引（含模块隔离禁区）

> **跨模块隔离铁律**：当定位或修改下表任一功能/性能问题时，**只准修改“直接定位文件”所属模块**；严禁跨 L4 兄弟模块私自 `#include`、严禁操纵其他模块私有 `HWND` 类名、严禁在 `include/coop/` 新增可变全局变量。任何跨域协作必须且只能通过 `include/coop/PluginSdk.h` (`CommandBus`) 或第 4.3 节已登记的命名管道契约完成！
> - **改 `modules/<A>` 业务域时**：严禁触碰 `modules/<B != A>`、`ui_host/gpui_shell` 内部视图态及 `libs/foundation` 底座。
> - **改 `ui_host/gpui_shell` 外观/页面时**：严禁顺带重写 `runtime_settings.json` / `hotkeys.ini` 宿主动态钩子快照，严禁触碰 `modules/*` 原生实现。
> - **改在线翻译 / CLI 同步时**：先核查 `pure_offline.flag`、`COOP_OFFLINE` / `COOP_PURE_OFFLINE` 与 `modules/ocr_translate/src/translate.cpp`、`modules/todo_sync/src/manual_sync.cpp` 四重离线熔断门禁（Fail-Closed，严禁绕过离线锁）。

| 症状 / 修改需求 | 直接定位文件（主修改区，无需盲搜全仓） |
|---|---|
| 构建环境、工具链路径、TEMP/CARGO_TARGET_DIR 越界（严禁写 C 盘） | `scripts/env_msvc.ps1`、`CMakeLists.txt`、`scripts/build_release.ps1`（禁改业务模块 `modules/*`） |
| GPUI 构建、图标版本资源、静态 CRT | `scripts/build_gpui.ps1`、`ui_host/gpui_shell/crates/coop_shell/build.rs`、`ui_host/gpui_shell/crates/coop_shell/Cargo.toml` |
| MSVC 编译选项、/WX 警告、静态 CRT | `CMakeLists.txt`、`libs/foundation/CMakeLists.txt`、`libs/platform_win/CMakeLists.txt` |
| 架构门禁报错（层间/同层互引、伪图标、写死宽度、SetTimer、地图失步） | `scripts/gates/verify_architecture.py`、`scripts/gates/update_codebase_map.py`、`CODEBASE_MAP.md` |
| RAII/Result/队列/内存水位/长路径/MiniDump | `libs/foundation/include/coop/foundation.h`、`libs/foundation/src/foundation.cpp`（禁引 L1–L5） |
| Mica 失效、D2D/DComp 设备丢失、渲染闪烁 | `libs/platform_win/include/coop/platform_win.h`（CompositionHost generation）、`libs/platform_win/src/platform_win.cpp` |
| 钩子丢事件、钩子卡顿、空闲 CPU 占用 | `libs/platform_win/src/platform_win.cpp`（HookBus、VSyncClock）、`libs/platform_win/tests/platform_win_tests.cpp` |
| 命名管道权限/连接失败 | `libs/platform_win/include/coop/platform_win.h`（create_user_pipe/open_user_pipe）、`ui_host/gpui_shell/crates/coop_shell/src/pipe.rs` |
| 全文搜索匹配、编码探测、正则、UTF-16 片段 | `crates/rust_content/src/simd.rs`、`crates/rust_content/src/matcher.rs`、`crates/rust_content/src/regex.rs`、`crates/rust_content/src/encoding.rs`、`crates/rust_content/src/snippet.rs`、`crates/rust_content/src/ffi.rs`；C 接口 `include/coop/RustContentKernel.h` |
| 秒搜免服务回退/长 UNC/MFT 增量/取消/EcoQoS | `modules/search_omni/src/module.cpp`、`modules/search_omni/src/engine.cpp`、`modules/search_omni/src/fixed_index.cpp`、`modules/search_omni/src/search.h`、`modules/search_omni/src/mft.cpp`、`modules/search_omni/src/user_index.h`、`modules/search_omni/src/thread_qos.h`、`modules/search_omni/src/content.cpp`、`modules/search_omni/src/ipc.cpp`（禁碰其他 `modules/*`） |
| 秒搜拼音/表达式/前缀过滤 | `modules/search_omni/src/PinyinEngine.cpp`、`modules/search_omni/src/SearchExpression.cpp`、`modules/search_omni/src/SearchPathPrefixCoalescer.h`、`modules/search_omni/src/SearchRequestLimits.h`、`modules/search_omni/src/expression_plan.inc`、`modules/search_omni/src/expression_match.inc` |
| 搜索服务进程起停/监听端点 | `apps/coop_tools_search_svc/main.cpp`、`apps/coop_tools_search_svc/CMakeLists.txt`、`modules/search_omni/src/ipc.cpp` |
| 抓屏黑屏/HDR/多屏 DPI/DXGI-GDI 回退 | `modules/capture_snip/src/Backend.cpp`、`modules/capture_snip/src/Hdr.cpp`、`modules/capture_snip/src/Overlay.cpp`、`modules/capture_snip/tests/SnipTests.cpp` |
| 擦除重建与本地模型回退 | `modules/capture_snip/src/MarkupInpaintPipeline.cpp`、`modules/capture_snip/src/Refiner.cpp` |
| 文字替换字形或背景异常 | `modules/capture_snip/src/GlyphSource.cpp`、`modules/capture_snip/src/TextReplaceEngine.cpp`、`modules/capture_snip/src/TextBackground.cpp` |
| 标注历史/擦除/美化/导出不一致 | `modules/capture_snip/src/Markup.cpp`、`modules/capture_snip/src/Markup.h`、`modules/capture_snip/src/Effects.cpp`、`modules/capture_snip/src/BeautyShell.cpp`、`modules/capture_snip/src/Export.cpp`、`modules/capture_snip/src/Hud.cpp` |
| 滚动长截屏拼接错位/粘性边/内存峰值 | `modules/capture_scroll/src/Scroll.cpp`、`modules/capture_scroll/src/Toolbar.h`、`modules/capture_scroll/src/Hybrid.h`、`modules/capture_scroll/src/Match.cpp`、`modules/capture_scroll/src/Stitch.cpp`、`modules/capture_scroll/tests/Tests.cpp` |
| 贴图缩放/GIF/穿透/冷图还原/分组 | `modules/capture_pin/src/Pin.cpp`、`modules/capture_pin/src/Image.cpp`、`modules/capture_pin/src/Window.h`、`modules/capture_pin/tests/Tests.cpp` |
| 录屏音画不同步/导出/AutoZoom 轨道/字幕 | `modules/capture_studio/src/studio.cpp`、`modules/capture_studio/src/media.cpp`、`modules/capture_studio/src/record.cpp`、`modules/capture_studio/src/timeline.cpp`、`modules/capture_studio/tests/timeline.cpp`、`modules/capture_studio/tests/export.cpp` |
| OCR 离线模型/Windows OCR 容灾/表格/原位译图/翻译 | `modules/ocr_translate/src/register.cpp`、`modules/ocr_translate/src/ocr.cpp`、`modules/ocr_translate/src/image.cpp`、`modules/ocr_translate/src/paint.cpp`、`modules/ocr_translate/src/table.cpp`、`modules/ocr_translate/src/translate.cpp`、`modules/ocr_translate/tests/test.cpp` |
| 剪贴板历史/隐私格式/粘贴队列/短语展开 | `modules/clipboard_input/src/module.cpp`、`modules/clipboard_input/src/store.cpp`、`modules/clipboard_input/src/native.cpp`、`modules/clipboard_input/src/expander.cpp`、`modules/clipboard_input/src/matcher.h`、`modules/clipboard_input/src/editor.cpp` |
| 手势/摇杆/边缘调节/Lua 沙盒/修饰键卡死 | `modules/window_gesture/src/domain.cpp`、`modules/window_gesture/src/input.cpp`、`modules/window_gesture/src/sandbox.cpp`、`modules/window_gesture/src/effects.cpp`、`modules/window_gesture/src/guard.cpp`、`modules/window_gesture/src/watcher.cpp` |
| 分屏/工作区/AltTab 窗口切换 | `modules/window_gesture/src/windows.cpp`、`modules/window_gesture/src/layout.h`、`modules/window_gesture/src/domain.cpp` |
| 对话框跳转/文件占用解锁/远程防卡键 | `modules/file_dialog/src/module.cpp`、`modules/file_dialog/src/dialog_navigator.cpp`、`modules/file_dialog/src/dialog_policy.cpp`、`modules/file_dialog/src/explorer_tracker.cpp`、`modules/file_dialog/src/path_memory.cpp`、`modules/file_dialog/src/file_locksmith.cpp`、`modules/file_dialog/src/remote_master.cpp`、`modules/file_dialog/src/dialog_ribbon.cpp` |
| 聚光灯放大/Keycast 全屏/主题 | `modules/present_assist/src/module.cpp`、`modules/present_assist/src/spotlight_core.cpp`、`modules/present_assist/src/spotlight_overlay.cpp`、`modules/present_assist/src/keycast_core.cpp`、`modules/present_assist/src/keycast_overlay.cpp`、`modules/present_assist/src/present_theme.h` |
| 手动同步包传输与请求构造 | `modules/todo_sync/src/manual_sync.cpp`、`modules/todo_sync/src/manual_sync.h`，接线另查 `modules/todo_sync/CMakeLists.txt` 和 `apps/coop_tools_cli/src/main.cpp` |
| 待办持久化/损坏备份/离线同步/`.ctpack` | `modules/todo_sync/src/module.cpp`、`modules/todo_sync/src/todo_store.cpp`、`modules/todo_sync/src/todo_ops.cpp`、`modules/todo_sync/src/pack_service.cpp`、`modules/todo_sync/src/pack_merge.cpp`、`modules/todo_sync/src/crypto.cpp`、`modules/todo_sync/src/paths.cpp`、`modules/todo_sync/tests/todo_sync_tests.cpp`、`modules/todo_sync/tests/pack_tests.cpp` |
| 取色/端口快杀/防休眠暗屏/音频切换清洗粘贴 | `modules/dev_inspector/src/module.cpp`、`modules/dev_inspector/src/color.cpp`、`modules/dev_inspector/src/process.cpp`、`modules/dev_inspector/src/awake.cpp`、`modules/dev_inspector/src/audio.cpp`、`modules/dev_inspector/src/clean.cpp`、`modules/dev_inspector/src/hud.cpp`、`modules/dev_inspector/tests/tests.cpp` |
| 主程序托盘/单实例/主机与 GPUI 联动/热键 | `apps/coop_tools_host/main.cpp`、`apps/coop_tools_host/ipc.cpp`、`apps/coop_tools_host/launch.cpp`、`apps/coop_tools_host/hotkeys.cpp`、`apps/coop_tools_host/host.h`、`apps/coop_tools_host/tests.cpp` |
| CLI 子命令/MCP 分帧/安全策略/管道客户端 | `apps/coop_tools_cli/src/main.cpp`、`apps/coop_tools_cli/src/mcp.cpp`、`apps/coop_tools_cli/src/policy.cpp`、`apps/coop_tools_cli/src/pipe_client.cpp`、`apps/coop_tools_cli/src/cli_json.cpp`、`apps/coop_tools_cli/tests/cli_tests.cpp` |
| GPUI 外壳主题/字重/弹簧/资产 | `ui_host/gpui_shell/crates/coop_shell/src/theme.rs`、`ui_host/gpui_shell/crates/coop_shell/src/typography.rs`、`ui_host/gpui_shell/crates/coop_shell/src/spring.rs`、`ui_host/gpui_shell/crates/coop_shell/src/assets.rs`、`libs/ui_d2d/include/coop/ui_d2d/ThemeTokens.h`、`libs/ui_d2d/src/ThemeTokens.cpp` |
| 主窗口布局、侧栏、Ctrl+K、首页/模块页/设置页 | `ui_host/gpui_shell/crates/coop_shell/src/shell_view.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/nav.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/home.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/module_pages.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/settings.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/settings_sections.rs`、`ui_host/gpui_shell/crates/coop_shell/src/command_palette.rs`、`ui_host/gpui_shell/crates/coop_shell/src/primitives/list.rs`、`ui_host/gpui_shell/crates/coop_shell/src/primitives/switch.rs`、`ui_host/gpui_shell/crates/coop_shell/src/primitives/button.rs` |
| 秒搜窗/QuickLook/托盘 Bento | `ui_host/gpui_shell/crates/coop_shell/src/views/search.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/search_engine.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/quicklook.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/quicklook_preview.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/tray.rs` |
| 剪贴板抽屉/SuperPanel/待办窗/翻译 IPC | `ui_host/gpui_shell/crates/coop_shell/src/views/clipboard.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_panels.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/clipboard_client.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/superpanel.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/superpanel_model.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/todo.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/todo_client.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/translator.rs`、`ui_host/gpui_shell/crates/coop_shell/src/views/translator_client.rs` |
| GPUI 与主机 IPC/事件/热键/设置/16 语种 | `ui_host/gpui_shell/crates/coop_shell/src/kernel_ipc.rs`、`ui_host/gpui_shell/crates/coop_shell/src/pipe.rs`、`ui_host/gpui_shell/crates/coop_shell/src/host_events.rs`、`ui_host/gpui_shell/crates/coop_shell/src/hotkeys.rs`、`ui_host/gpui_shell/crates/coop_shell/src/settings_store.rs`、`ui_host/gpui_shell/crates/coop_shell/src/i18n.rs`、`ui_host/gpui_shell/crates/coop_shell/src/lib.rs`、`ui_host/gpui_shell/crates/coop_shell/src/main.rs`、`ui_host/gpui_shell/crates/coop_shell/src/tests.rs` |
| 工具 ID/键名/域映射不一致 | `include/coop/ToolId.h`、`ui_host/gpui_shell/crates/coop_shell/src/catalog.rs` |
| 模块注册、回调重入 Busy、卸载顺序、广播未送达 | `include/coop/PluginSdk.h`、`libs/plugin_sdk/CommandBus.cpp`、`libs/plugin_sdk/KernelTests.cpp` |
| GPUI↔C++ 本地帧解析失败/ACK 不匹配 | `include/coop/KernelIpc.h`、`include/coop/KernelIpc.hpp`、`libs/plugin_sdk/KernelIpc.cpp`、`libs/plugin_sdk/gpui_ipc.rs` |
| 设置项缺失、Schema 行数 | `include/coop/SettingsSchema.h`、`libs/plugin_sdk/SettingsSchema.cpp` |
| 图标显示为方块/文字伪图标/缺图标 | `assets/icons/manifest.json`、`assets/icons/tool-map.json`、`libs/ui_d2d/include/coop/ui_d2d/IconRegistry.h`、`libs/ui_d2d/src/IconData.inc`、`ui_host/gpui_shell/crates/coop_shell/src/assets.rs` |
| 按钮/键帽折行破框、Pill 测量 | `libs/ui_d2d/include/coop/ui_d2d/DynamicPillLayout.h`、`libs/ui_d2d/src/DynamicPillLayout.cpp`、`ui_host/gpui_shell/crates/coop_shell/src/primitives/button.rs` |
| 浮动条遮挡光标/任务栏/跨屏 DPI | `libs/ui_d2d/include/coop/ui_d2d/HudAvoidanceEngine.h`、`libs/ui_d2d/src/HudAvoidanceEngine.cpp`、`modules/file_dialog/src/dialog_ribbon.cpp`、`modules/present_assist/src/keycast_overlay.cpp` |
| 纸感噪点/背景质感 | `libs/ui_d2d/include/coop/ui_d2d/NoiseBrush.h`、`libs/ui_d2d/src/NoiseBrush.cpp` |
| SVG path 解析或几何缓存异常 | `libs/ui_d2d/include/coop/ui_d2d/SvgPathGeometry.h`、`libs/ui_d2d/src/SvgPathGeometry.cpp` |
| 看图器解码/缓存/渲染/布局/IPC/入口 | `ui_host/photo_viewer/src/main.cpp`、`ui_host/photo_viewer/src/viewer_app.cpp`、`ui_host/photo_viewer/src/decoder_dispatch.cpp`、`ui_host/photo_viewer/src/decoder_common.cpp`、`ui_host/photo_viewer/src/decoder_wic.cpp`、`ui_host/photo_viewer/src/decoder_anim.cpp`、`ui_host/photo_viewer/src/decoder_psd.cpp`、`ui_host/photo_viewer/src/decoder_extra.cpp`、`ui_host/photo_viewer/src/viewer_cache.cpp`、`ui_host/photo_viewer/src/viewer_renderer.cpp`、`ui_host/photo_viewer/src/viewer_layout.cpp`、`ui_host/photo_viewer/src/viewer_folder.cpp`、`ui_host/photo_viewer/src/viewer_ipc.cpp`、`ui_host/photo_viewer/tests/photo_viewer_tests.cpp` |
| 系统深色/减弱动画/内存/GPU 探测 | `ui_host/gpui_shell/crates/coop_shell/src/win32_host.rs` |
| 许可、上游归属、第三方 SPDX 待核查项 | `LICENSE`、`LICENSE-EXCEPTION.md`、`NOTICE.md` |
