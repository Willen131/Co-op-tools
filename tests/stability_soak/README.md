# U4 便携压测

### 输入时刻取证

两套守卫共用 `input_guard.py`。风暴的 `injections.jsonl` 和前台采集的 `events.jsonl` 中，每批输入的 `input_timing` 记录退出分支、第一条和最后一条已验证钩子的接收时刻。钩子时刻依次为系统毫秒计数和性能计数器纳秒值。`transitions` 只记录发键前基线及此后发生变化的读数，每项依次为 `GetLastInputInfo` 的毫秒值、观察时的性能计数器纳秒值、已核验事件数。`send_return_ns` 和 `exit_ns` 用于分开发送和观察耗时。两种时钟不能直接相减。

只有发送数、已核验事件数和系统末次输入时间戳均与本批匹配才写入 `after_tick`。出现 `unexpected_tick`、`tick_reverted`、`previous_tick_timeout` 或其他非成功分支时，保留失败和旧基线。时间戳变化本身无法识别操作者，也不能证明剪贴板被改写。禁止将后续采样当成本次成功或自动重发。

仅主控在独立且可丢弃的 Windows x64 会话运行实测。需要 MSVC、Ninja、CMake、NumPy、Pillow 和已集成的 Release 静态库。验收候选固定为 `bin\release` 与对应的 `.build\integrated\baseline-release.json`。离线检查只做文件暂存和单元测试。

~~~powershell
. "./scripts/env_msvc.ps1"
& "./scripts/run_isolated_soak.ps1" -SelfTest -Candidate "bin\release" -Baseline ".build\integrated\baseline-release.json"
~~~

## 前台实测

确认没有其他 Co-op Tools、私人内容或人工输入，初始剪贴板为空，主屏完整显示 1120×740 DIP。实测使用同一窗口站，操作前台、剪贴板和自建回环端口。运行器拒绝接管已有剪贴板。

~~~powershell
& "./scripts/run_isolated_soak.ps1" -Run -Candidate "bin\release" -Baseline ".build\integrated\baseline-release.json" -TimeoutSeconds 7200
~~~

- 在 .build/u4soak 新目录按清单复核并复制六 PE、候选 assets 和 resources/i18n，校验八个 ONNX 后放入 models。数据只来自新建沙盒，使用便携、纯离线和搜索夹具标志。完整流程仍验证损坏图像、访问拒绝、独占锁、长路径、坏备份及保护名单。
- 仅自建 Python 子进程在 127.0.0.1 独占临时 TCP 端口。自动确认前检查唯一端口行、列表、父属对话框、靶 PID、完整映像路径和子进程句柄状态。禁止用真实系统进程演练。白名单测试用合成名称和 PID 直接调用生产函数。
- 使用便携 hotkeys.ini 显式选用 Ctrl+Alt+Shift+C。Alt+Space 若被低层钩子过滤则记失败，不补发 WM_HOTKEY。托盘在 Default 独立便携实例验证，核对 Job、映像、窗口和管道服务端 PID，必要时用 UI Automation 聚焦自建主窗。随后 20 轮各自计时，要求最小化、真实图标矩形、定向宿主 NIN_SELECT 回调与恢复前台均成功。全程不点击 Explorer。其他项目使用专用桌面，WM_APP+11 打开主页。搜索模块页依次关闭六枚工具开关后点击“全部启用”，核对轨道恢复。当前界面无独立的“全部停用”动作。
- 设备探针在生产 CompositionHost 的真实绘制回调中连续 invalidate，检查 D2DERR_RECREATE_TARGET、重建代次和接下来的两帧。故障发生在探针内，未对宿主注入代码。暗屏比较 CAPTUREBLT 和实际取色器复制值，验证同一点、覆盖范围、透明度和显示亲和性。
- 每轮中英双语、四主题、七页。GPUI 依靠导航标记、按钮颜色和位置、侧栏及页面像素摘要验证。布局、色彩管理或遮挡使识别失败时保留失败，不能将其算成通过。每轮固定结束状态采集宿主和 GPUI 私有工作集字节、GDI、USER、句柄。第 21 至 100 轮按进程计算 OLS。私有工作集每轮斜率须小于 16 KiB，GDI、USER 及进程句柄斜率均须非正。GPUI 打开或预热时私有工作集采样峰值不得超过 70 MiB。界面进程退出后另测托盘，峰值不得超过 15 MiB。CPU 按单核计，静默至少 10 秒，两进程合计须低于 0.05%。约每 200 ms 查询 Job 子进程（排除运行器和存活的自建靶子） IPv4/IPv6 TCP 监听和 UDP 绑定，间隔内的瞬态端口可能漏采。

## 结果

hot.jsonl 记录首帧与 35 ms 时限，storm.jsonl 的完整生命周期另计发键前和关窗后的两次连续检查。主窗必须处于前台并持有键盘焦点，已知浮层不可见，菜单、捕获和按键均已释放。秒搜获得焦点后才发 WM_CLOSE。storm.jsonl 记录发键前后状态和 SendInput 提交数，提交成功不证明宿主收到按键。失败时 first_failure.action 还保留目标窗口可见性、前台变化及失败现场。测试不重发热键，单次仍须小于 1500 ms。

取色器始终保留 WDA=17。主控实跑前显式设置进程环境 `COOP_PICKER_DIAG=1`，U4 只收 121 格统计、提交和呈现时序。复验从风暴顺序推导每次代次，核对注入、焦点、捕获、宿主创建时间、取色窗口和自建色块。每次热唤醒从注入到呈现见证上界须 ≤35 ms。仅有提交、缺证或超限都拒绝放行。离线回归可执行 `py -3 -B -I tests/stability_soak/test_frames_picker.py`。

idle.jsonl 独立记录两端的 PID、内核与用户 CPU 原值（100 ns）、采样时长、桌面和前序阶段状态。关闭阶段采样遇到 WinError 87 时，sample_exit.jsonl 记录出错位置和原句柄的退出状态。仅在一个采样周期内确认正常退出才接受该竞态。其他监控错误详见 monitor_failure.jsonl。

actions.jsonl 在动作发送前记录轮次、按键或页面。失败时 processes.jsonl 与报告的 process_history 根据保留的进程句柄记录存活状态、退出码和系统退出时间，用于和动作时间对照。commands.jsonl 指向直接执行的命令错误输出。宿主错误输出为 host.stderr.log。生产宿主创建 GPUI 时禁用句柄继承，测试端无法通过该文件获取 GPUI 的标准错误。时间相邻只用于定位，不能单独判定崩溃原因。

守卫日志先输出同一 GUID 的 -tray 目录报告，再输出专用桌面报告。两阶段核对六个 PE、探针、基线和资源摘要。只有退出码 0、mode 为 full 且 release_pass 为 true 才通过本工具。未完成时保留 incomplete 或 failed。原始记录同目录下按 tray、storm、lifecycle、pages、curve、resources_curve、endpoints、child_endpoints、pixel_samples、failures 分为 JSONL。monitor.sampled_peaks 报告宿主与 GPUI 的采样峰值，时间戳单位为纳秒。保留沙盒供复查，不扫描工作区以外的转储目录。自检和完整实跑均可反复执行，每次使用新目录。

## 正式冷启动双轨门禁（ST01 / WU02）

- 轨道 A：每次全新副本的原始发起启动至真实合成首帧耗时 `fresh_copy_total_ms` 原样保留，不受 600 ms 阈值替代，不预热、不删减观测时间。
- 轨道 B：同一全新 GPUI 进程 `main` 首行 QPC 到独立观察的真实合成首帧 `app_cold_first_frame_ms` 必须 ≤ 600 ms。仅冷阶段显式设置 `COOP_GPUI_ENTRY_RECEIPT=1`，入口凭证绑定进程 PID、创建 FILETIME、QPC 频率、原始起止时间、文件摘要；缺失、乱序、冷暖身份混用或应用耗时超限均硬拒绝。
- ST01 从原始捕获的客户区像素和保留进程证据回放；WU02 从各主题独立冷阶段的图像、进程及单调时钟回放。20 次托盘还原、暖态真实热键、取色与清理要求不变。正式包必须绑定同一最终构建指纹且完整门禁通过。
