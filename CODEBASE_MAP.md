# Co-op Tools — 架构判断与高危边界（核心约束 <=80 行）
<!-- GENERATED MAP SHA256: b764767053d87e152a9385ce7eab3d3fe1f62d7a9f0dd9a40ab1024cadcbbbe1 -->

> 文件清单、类型签名、ToolId 与热键表以源码为准；层边界、单一写者、外网白名单、死导出与 UX 红线由 `scripts/gates/verify_architecture.py` 与 `scripts/gates/verify_ux.py` 强制执行。
> 一键自检：`py -3 -B scripts/gates/check_all.py`（仅确认专用、无人输入且空剪贴板的测试会话后，加 `--with-tests --dedicated-session` 运行完整 Rust / CTest 套件）。

## 1. 模块边界与产物约定

- **单向分层与跨域通信**：遵循 L0 (`foundation`) → L1 (`platform_win`) → L2 (`include/coop` / `plugin_sdk`) → L3 (`rust_content` / `ui_d2d` 互隔) → L4 (`modules/` 兄弟域互隔) → L5 (`apps/` / `ui_host/` 互隔)；跨域一律走 L2 `CommandBus` 或命名管道。
- **构建与发行目录**：所有临时、构建与 Cargo 缓存锁定在仓库 `.build/` 与 `.cargo_target/`，禁写 `C:` 盘；唯一发行验收目录为 `bin/release`（历史编号目录不作为验收输入）。

## 2. 跨进程所有权与 Fail-Closed 铁律

- **单一写者**：`ui_host/gpui_shell/crates/coop_shell/src/settings_store.rs` 独占写 `settings.json`、`runtime_settings.json`、`hotkeys.ini`、`appearance.txt`、`pure_offline.flag`；宿主 `CoopTools.exe` 独占写 `hotkeys.effective.json`（只发布真实生效/冲突真相，GPUI 绝不回写 `hotkeys.ini`）。
- **四重离线熔断（Fail-Closed）**：仅 `modules/ocr_translate/src/translate.cpp` 与 `modules/todo_sync/src/manual_sync.cpp` 允许发起网络请求，修改前必须先过 `pure_offline.flag`、`COOP_OFFLINE` / `COOP_PURE_OFFLINE` 与配置离线锁；异常中断一律保持离线。
- **零隐私落盘 & 管道边界**：跨进程通信仅用当前用户 SID DACL 命名管道（`CoopTools.Kernel.v1` / `Events.v1` / `Search.v1`）；剪贴板隐私格式禁落盘；`ManualPackSync` 仅供显式 CLI 阻塞调用，禁入 UI 与 MCP。

## 3. 线程亲和与高危排障锚点

- **UI 线程与钩子**：`CommandBus` 仅在 UI 线程同步调用；`HookBus` / 键盘回调严禁分配内存或直接调业务模块，必须先投递至 UI 线程；异步消费 `Summon` 载荷前必须先深拷贝。
- **连按丢请求 / 退出竞态**：宿主 IPC 用 `SingleFlightGate` 可移动租约延长占用至异步交接完成；崩溃转储查便携目录 `data/crash`。
- **截图黑屏或首帧闪烁**：先查 `modules/capture_snip/src/Backend.cpp` 的 8×8 `nonBlackFrame` 检测与 GDI 回退，再查 `modules/capture_snip/src/Overlay.cpp` 隐藏态首绘与显窗顺序。
- **粘贴丢焦 / 卡键**：查 `libs/platform_win/src/platform_win.cpp` 的 `FocusSnapshot` 与 `HeldKeyLedger`；宿主持有 `CoopTools_KeyGuard` 匿名管道在崩溃 EOF 时补发修饰键释放。
- **搜索与辅助窗误关**：普通权限冷启动区分 `userReady` 与 `userFullReady`；焦点失焦由 `ui_host/gpui_shell/crates/coop_shell/src/standby.rs` 与 `ui_host/gpui_shell/crates/coop_shell/src/focus_dismiss.rs` 协同代际判断，先核查钉住状态。
- **测试红线**：隔离桌面消息测试无法证明物理键状态或真实鼠标命中；前台压测与采集器只能在无人工输入、剪贴板为空的专用会话运行，且严禁从测试夹具通配复制同名可执行文件。
