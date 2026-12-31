# U4 桌面守卫

命令与环境要求见上级 README。PowerShell 的 -SelfTest 只运行离线检查，原生守卫只调用 --clipboard-offline。守卫自身的 CTest 正常、超时和崩溃模式都需要切换桌面，限主控在独立会话执行。

-Run 先在 Default 上使用 destroy_ui.flag 做 20 次真实托盘回调、冷开启及关窗退出后的测量。此阶段不发送输入，GetLastInputInfo 或剪贴板序号发生变化即中止。随后在专用桌面启动默认预热池并执行输入测试。整个流程只在无人操作的非提权测试会话运行。

仅限独立测试会话的空白窗口站。切换桌面不会隔离同一窗口站的剪贴板。监督进程在创建桌面前检查，控制进程在启动载荷前再次持锁核验。非空、仍有所有者、枚举失败、序号或输入时刻不符均拒跑。`-UseClipboard` 保留参数兼容性，不再授权接管非空剪贴板。守卫不提取原内容，不创建内存或磁盘快照。

测试夹具持锁发送文本、DIB、取色观察和清空回执。匿名管道只传类型、格式、前后序号、核验后的输入时刻、PID 和 HWND。控制进程在每轮等待时收取，Job 排空后再次排空管道。仅最终清空回执和持锁验空、桌面、序号、输入时刻全部一致才认可清理。输入异常、锁忙或归属不明立即中止，禁止自动重试。原窗口已销毁时无法重证所有权，两层原生守卫都不会清空或回写。异常退出可能留下自建夹具，日志标记 `recovery=failed-preserved`。

父守卫和控制进程各自保留原输入桌面句柄，控制进程监视父进程、取消事件、输入桌面和超时。内核创建载荷时原子加入专用 Job。异常时只终止自建进程树。每层守卫最多等待约 3 秒确认桌面恢复。仅在专用测试桌面仍为输入桌面时尝试切回原桌面。遇锁屏、UAC 或其他桌面时不会强行切换，超时会报告恢复失败。两个守卫同时被强杀或系统中断无法保证恢复。

控制台给出每次独立的日志路径，日志依次打印托盘和专用桌面结果路径。退出码 124 表示超时，125 表示运行器失败，正常完成透传脚本状态。放行仍须原报告为 full 且 release_pass 为 true。自测和单项托盘证据均不能单独放行。

## 诊断开关透传

`run_chaos_soak.py` 仍会清除全部 `COOP_`、`COOPTOOLS_` 环境变量及其它隔离设置，唯独以下四个名字完整相等且值恰为 ASCII `1` 的开关会保留到已创建 `portable.flag` 的自建沙盒中的程序端：

- `COOP_CAPTURE_DIAG=1`：抓取阶段耗时写入沙盒 `data/capture-diag.log`。
- `COOP_GPUI_PANIC_TRACE=1`：外壳 panic 时写入沙盒 `gpui-panic-<pid>.log`。
- `COOP_HOTKEY_DIAG=1`：保留给热键诊断开关。
- `COOP_PICKER_DIAG=1`：取色器 121 格与呈现时序诊断开关。

其它值（含 `true`、` 1`、`01` 等）以及相似前缀（如 `COOP_CAPTURE_DIAG_EXTRA`、`COOP_GPUI_PANIC_TRACE2`）一律清理。runner 只把实际启用的开关名（排序后的列表）记录在本次沙盒 `result.json` 的 `diag_switches` 字段，不记录任何其它环境变量的名字或值。

PowerShell 示例（仅使用诊断开关运行完整放行流程；`-SelfTest` 走同一清理路径）：

~~~powershell
$env:COOP_CAPTURE_DIAG = "1"
& "./scripts/run_isolated_soak.ps1" -Run -Candidate "bin\release" -Baseline ".build\integrated\baseline-release.json" -TimeoutSeconds 7200
~~~

运行后在本次沙盒报告的 `diag_switches` 核对是否恰为 `["COOP_CAPTURE_DIAG"]`，再查看 `data/capture-diag.log`。可同时设置多个受支持的开关，值必须严格为 ASCII `1`。

