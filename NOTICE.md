# Co-op Tools — NOTICE

## 当前 Windows x64 构建的依赖清单

随附的 `THIRD_PARTY_NOTICES.txt` 列出 Cargo 按 x86_64-pc-windows-msvc 解析的 450 个外部包和 vcpkg 安装的 31 个包，包括构建工具与测试依赖。清单使用包清单声明的许可表达式，旧式双许可斜杠规范化为 OR。它记录构建依赖范围，最终二进制实际包含的组件还需结合链接结果核对。

许可与署名文件在 `third_party/notices/`，按原始字节的 SHA-256 命名并去重。部分 Rust 包未随包附带许可文本，已按包内记录的源码提交补取并列明来源。mac 0.1.1 与 seahash 4.1.0 的作者、许可声明和随附通用条款见第 5 节。模型和素材见第 6 节。

## 1. 版权与许可

- **Co-op Tools**（包名 `Co-op-Tools`，主程序 `CoopTools.exe`）Copyright (C) 2026 Co-op Tools contributors。
- 本项目整体以 **GNU General Public License v3.0（SPDX: GPL-3.0-only）** 发布，许可证全文见根目录 `LICENSE`（与上游 Tools3000 的 GPL-3.0 文本逐字节一致）。
- Windows 系统库与 MSVC / Rust 运行时链接例外见 `LICENSE-EXCEPTION.md`（保留上游例外原文并扩展至 Co-op Tools 版本）。

## 2. 上游衍生致谢

Co-op Tools 是 **Tools3000** 的修改版衍生作品（GPL-3.0）：

- 上游项目：`yuan278501381/Tools3000` — https://github.com/yuan278501381/Tools3000
- 上游版权：Copyright (C) 2026 Yy1 (yuan278501381) & Tools3000 contributors
- 参照快照：上游 main 分支 commit `f012a57a6d3fcdd1ce1ad33a5d7cc7662f00c548`，版本 1.7.11
- 衍生说明：Co-op Tools 重命名品牌与命名空间、重写六层架构并移植/升级上游功能。依据 GPL-3.0，上游代码及其衍生部分继续受 GPL-3.0 约束；上游原始版权与许可声明予以完整保留，未移除或替换。
- 已确认在源码头注释中保留上游版权的已落盘文件：`include/coop/RustContentKernel.h`、`crates/rust_content/src/lib.rs`（Copyright (c) 2026 yuan278501381 & contributors, GPL-3.0）、`libs/plugin_sdk/SettingsSchema.cpp`（Based on settings_model by yuan278501381 and contributors, GPL-3.0）。

## 3. 上游第三方依赖清单（来源：上游 `third_party/dependency-metadata.json` 与 vcpkg.json）

状态：**待迁入**——以下资源尚未复制到本工作区，仅在移植对应模块时按原许可与归属迁入。

| 组件 | 版本 | SPDX / 许可 | 上游路径 | 状态 |
|---|---|---|---|---|
| @fontsource/noto-sans-sc | 5.3.0 | OFL-1.1 | resources/fonts/noto-sans-sc-500.woff2 | 待迁入 |
| nice-camera-click (mmaruska, freesound 167556) | 167556 | CC0-1.0 | resources/sounds/screenshot.wav | 待迁入 |
| OpenCC-Dictionaries | 1.1.9+d2d21fda | Apache-2.0 | resources/opencc/t3k_opencc.bin | 待迁入（须重命名去除旧品牌前缀） |
| html-parse-stringify | 3.0.1 | MIT | 仅上游 third_party/licenses 存有许可文本 | 待核查：当前工作区未发现使用点 |

## 4. Windows x64 静态依赖

项目使用 vcpkg 基线 `8cdd1410ea4e2b65c7e5176e63237240460886a6`，启用 `support`、`media`、`vision` 三组特性。下表按本次构建的安装记录列出版本。完整清单包含 31 个包，详见 `THIRD_PARTY_NOTICES.txt` 的 vcpkg 部分。表中链接指向随包保存的原始声明。

| 包 | 已安装版本 | 声明 |
|---|---|---|
| ffmpeg | 8.1.2 | [查看原文](third_party/notices/8177f97513213526df2cf6184d8ff986c675afb514d4e68a404010521b880643.txt) |
| fmt | 12.2.0 | [查看原文](third_party/notices/a65fcc5a1095fc33cc37e4fff69366e49d7e92f613558a2b95ed1b70e33758b4.txt) |
| gtest | 1.17.0#2 | [查看原文](third_party/notices/9702de7e4117a8e2b20dafab11ffda58c198aede066406496bef670d40a22138.txt) |
| libvpx | 1.16.0#2 | [查看原文](third_party/notices/8267348d5af1262c11d1a08de2f5afc77457755f1ac658627dd9acf71011d615.txt) |
| libwebp | 1.6.0#2 | [查看原文](third_party/notices/050b5ba2c8eb0bd3b996e12ef79312a1c62237f2de1b3c609843f00bb74744f3.txt) |
| lua | 5.5.0#1 | [查看原文](third_party/notices/bcd33574c27f6080227850c848840f9a82e3c3d55747d231d2b8ac78c0766de0.txt) |
| nlohmann-json | 3.12.0#2 | [查看原文](third_party/notices/46a65cffd1ea955132d95a8dd921640714a8d6b537d2e4e482d31145ae95b603.txt) |
| nu-book-zxing-cpp | 2.3.0 | [查看原文](third_party/notices/c6596eb7be8581c18be736c846fb9173b69eccf6ef94c5135893ec56bd92ba08.txt) |
| opencv4 | 4.12.0#3 | [查看原文](third_party/notices/e5313db48cd388bb81b5f748aa9ba8b979e592e49ca7cc612ad8c4b01168f6f2.txt) |
| openh264 | 2.6.0#4 | [查看原文](third_party/notices/dd5c1c9668512530fa5a96e4c29ac4033d70a7eeb0eed7a42fddb6dd794ebdbb.txt) |
| opus | 1.5.2#1 | [查看原文](third_party/notices/01e1167d54a096d123cf6dfbbeb19587278845c6481d2d66d545669846079551.txt) |
| sol2 | 3.5.0#1 | [查看原文](third_party/notices/4e171f2251b1170c0a6c9e836a36605565eee238cd64abf50ad43a01c9412ce4.txt) |
| spdlog | 1.17.0 | [查看原文](third_party/notices/d678c20826e1392578508e1c78649a1e3c31bda05ef4388d967dbd654461b140.txt) |
| x264 | 0.164.3108#2 | [查看原文](third_party/notices/32b1062f7da84967e7019d01ab805935caa7ab7321a7ced0e30ebe75e5df1670.txt) |
| zlib | 1.3.2#1 | [查看原文](third_party/notices/e32ff4e00d9d94930537635291da39e7e612703334bf6fde8c7f1686fe8a45a2.txt) |

FFmpeg 的实际启用特性与链接组件需随分发版本复核，包括 GPL 组件和对应源码获取方式。测试和构建工具单独列入依赖清单，不能据此推断其代码已链接进发布程序。

## 5. Rust 依赖

Windows 窗口后端来自 gpui-pre-windows 0.3.16（Apache-2.0，Copyright 2022–2025 Zed Industries, Inc.）。Co-op Tools 修改了帧唤醒与窗口隐藏时的交换链管理。原始授权见 `ui_host/gpui_shell/patches/gpui-pre-windows/LICENSE-APACHE`，源码差异见同目录 `frames.patch`。依赖清单中的对应记录指向上游原包。

Windows D3D11 渲染后端来自 gpui-pre-d3d11 0.3.16（Apache-2.0，Copyright 2022–2025 Zed Industries, Inc.）。Co-op Tools 新增了空闲态 `D3D11Session::trim()`（`IDXGIDevice3::Trim()`）接口。原始授权见 `ui_host/gpui_shell/patches/gpui-pre-d3d11/LICENSE-APACHE`，源码差异见同目录 `trim.patch`。依赖清单中的对应记录指向上游原包。

- 根 `crates/rust_content`：`Cargo.lock` 仅含本仓包 `rust_content`，**零 crates.io 依赖**。注意：上游 `tools3000_content_rs` 的 Cargo.toml 声明 `license = "MIT"`，而同一批源文件头注释写 GPL-3.0；本仓已统一声明 GPL-3.0-only。**待核查**：上游该 MIT/GPL 声明冲突需在正式发布前确认。
- GPUI 宿主锁文件共 784 个包，包括宿主、使用本地补丁的 Windows 后端和 782 个 registry 包。Windows x64 的离线 Cargo 元数据包含 450 个外部包，其中 449 个来自 registry，另一个为 Windows 后端。按名称和版本逐项匹配 `THIRD_PARTY_NOTICES.txt`，无漏项或多余项。锁文件另有 333 个其他目标或未启用的依赖，本清单未涵盖它们。
- mac 0.1.1 的清单声明为 MIT OR Apache-2.0，随附 [MIT 条款](third_party/notices/23f18e03dc49df91622fe2a76176497404e46ced8a715d9d2b67a7446571cca3.txt)与 [Apache-2.0 条款](third_party/notices/62c7a1e35f56406896d7aa7ca52d0cc0d272ac022b5d2796e7d6905db8a3636a.txt)。对应[发行提交](https://github.com/reem/rust-mac/commit/66afc663b68a65633ea165c742b5a9c6734581c2)。
- seahash 4.1.0 的清单声明为 MIT，随附同一份 MIT 条款。[发行包的版本记录](https://docs.rs/crate/seahash/4.1.0/source/.cargo_vcs_info.json)指向提交 `94b632aeac099031c373599313d5b5f0acbbaec0`。
- 以上条款为分发时按清单补充的通用文本。作者署名取自各版本的清单，尚未取得两个发行版本上游单独发布的版权声明原件。

以下两个发行包的本地归档均包含许可字段，均未找到单独的 LICENSE、COPYRIGHT 或 NOTICE 文件。下表记录包内作者信息和可复查的原始归档摘要，不推定上游未明示的版权年份。

| 发行包及来源 | 包内作者 | 许可字段 | 发行包 SHA-256 |
|---|---|---|---|
| [mac 0.1.1](https://docs.rs/crate/mac/0.1.1/source/Cargo.toml) | Jonathan Reem | MIT/Apache-2.0 | `c41e0c4fef86961ac6d6f8a82609f55f31b05e4fce149ac5710e439df7619ba4` |
| [seahash 4.1.0](https://docs.rs/crate/seahash/4.1.0/source/Cargo.toml.orig) | ticki、Tom Almeida | MIT | `1c107b6f4780854c8b126e228ea8869f4d7b71260f962fefb57b996b8959ba6b` |

## 6. 内置资产与待核查项

- 品牌徽标见 `assets/brand/`。图标库含 73 枚核心 24×24 SVG（登记于 `assets/icons/manifest.json`，生成脚本 `libs/ui_d2d/tools/gen_icons.py`）及 1 枚外壳独立图标 `hotkey-warning.svg`（共 74 枚）。发布前需复核图标来源和上游 Lucide Icons（ISC）的适用范围。
- 可选增强包包含 8 个 ONNX 文件，来自 RapidOCR v3.10.0，原始模型来自 PaddleOCR。原始权重版权归 Baidu 和相应 PaddleOCR 权利人所有。八个摘要均与下载版本及 v3.10.1 注册表一致。详见[来源、版本范围和署名](OCR_MODELS.md)，随附 [PaddleOCR 许可](third_party/notices/3840c5c0c61c294264d2dd77b8777be6ddd90121ef4e0e64abcd22edea581d6e.txt)和两个版本的模型声明。核心便携包不包含权重。
- 上游 README 致谢的其他设计灵感/工具（Picasa、PowerToys、Snipaste、FastStone、ShareX、Ditto、WGestures、AutoHotkey、vibeslop/AltTabio、MI-GAN、SignPath）不构成代码复制；若后续移植任何上游内嵌素材，须逐项补登来源与 SPDX。
