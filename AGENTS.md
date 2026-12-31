# Co-op Tools — 工程红线与协作规范（核心规则 <=80 行）

> 架构分层、文件清单与符号入口见 `CODEBASE_MAP.md`；本文件仅约定不可违背的工程边界与验证命令。

## 1. 磁盘与产物红线
- **严禁写 `C:` 盘**：所有构建缓存、Cargo target、临时测试目录、发布产物与备份严格限定在仓库 `.build/`、`.cargo_target/`、`dist/` 及 `F:\dot_workspace\`。
- **唯一发布目录**：`bin/release` 仅由 `scripts/build_release.ps1` 集成生成 6 枚静态 CRT (`/MT`) PE 并绑定 `fingerprint-release.json` / `baseline-release.json`。

## 2. 六层单向依赖与单文件硬限
- 严格遵循 `L0 foundation` → `L1 platform_win` → `L2 include/coop & plugin_sdk` → `L3 rust_content / ui_d2d`（互隔）→ `L4 modules/<12域>`（兄弟域零互引）→ `L5 apps/ & ui_host/`（同层零互引）。
- 单文件硬红线 `< 1,400` 行，每个源码/脚本保留标准 6 行文件头（`Purpose/Entry/Scope/Thread/Ownership/Failure`），目录或文件增删后必须运行 `py -3 -B scripts/gates/update_codebase_map.py`。

## 3. 安全边界、单写者与离线熔断
- **零网络监听端口**：所有本地 IPC 仅使用当前用户 SID DACL + `SE_DACL_PROTECTED` + `PIPE_REJECT_REMOTE_CLIENTS` 命名管道（`CoopTools.Kernel.v1` / `Events.v1` / `Search.v1`）。
- **单一写者**：`ui_host/gpui_shell/crates/coop_shell/src/settings_store.rs` 独占写 `settings.json`、`runtime_settings.json`、`hotkeys.ini`、`appearance.txt`、`pure_offline.flag`；宿主 `CoopTools.exe` 独占写 `hotkeys.effective.json`。
- **四重离线熔断（Fail-Closed）**：仅 `modules/ocr_translate/src/translate.cpp` 与 `modules/todo_sync/src/manual_sync.cpp` 允许外网请求，必须同时通过 `pure_offline.flag`、`COOP_OFFLINE` / `COOP_PURE_OFFLINE` 与配置离线锁；`ManualPackSync` 仅限 CLI 显式调用。
- **隐私剪贴板零落盘**：密码管理器与隐私剪贴板格式严禁写入 SQLite 或磁盘缓存。

## 4. 线程、功耗与真机验收门禁
- `CommandBus` 仅限 UI 线程同步调用；`WH_KEYBOARD_LL`/`WH_MOUSE_LL` 钩子回调严禁分配内存或阻塞。
- 隐藏/托盘空闲态零轮询、零 VSync 空转，自动进入 EcoQoS 并修剪工作集（10s 稳态 CPU `< 0.05%`、托盘私有工作集 `< 15 MiB`）。
- 核心验证命令（禁止放宽 `<=35 ms` / `<=600 ms` 门限、禁止篡改 `picker_present.py` / `package_release.py`）：
  - 静态全检：`py -3 -B scripts/gates/check_all.py`
  - 完整构建：`powershell -NoProfile -File scripts/build_release.ps1 -PythonExe python.exe -Jobs 2`
  - 全量单测：`ctest --test-dir .build/integrated --output-on-failure --no-tests=error` 与全工作区 `cargo test --locked --offline`
  - 真机采集与长稳：`scripts/run_ux_capture.ps1 -Run -UseClipboard`、`scripts/run_isolated_soak.ps1 -Run -UseClipboard`
