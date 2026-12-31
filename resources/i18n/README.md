# Co-op Tools 语言包

清单沿用 v1，按原始 ID、code、bundle、枚举与 dir 标识语言。telemetry 仅为兼容字段，不触发网络请求。每包保存 10,394 个原有字符串、175 个 coop 字符串（含 77 个 coop.shell 界面词条和 32 个按工具键索引的 coop.descriptions 说明）及 16 个 `hotkeyIssue` 词条（合计 10,585 键），另配套 `hud/*.json`（每语 186 键）。原作者与许可归属由发行包根目录的 NOTICE 统一承载。保留已停用服务的键以兼容旧调用，宿主应隐藏这些入口。

## 查询协议

1. 宿主先把系统或用户语言解析为清单的 code 或 bundle，得到 resolved_code。以不区分大小写的精确匹配查找，允许下划线代替连字符。例如 zh-TW 对应 zh-TW，zh-CN 对应 zh，en-US 对应 en。不得把所有中文直接截成 zh。只使用清单中的 bundle 作为文件名。
2. 按 **resolved_code → en → key** 逐键查询。按点分路径读取嵌套对象。语言未知、无法加载、缺键、非字符串或全空白均视为缺失。英文仍缺失时原样返回完整键。返回原始字符串后再按既有协议替换占位符。阿拉伯语沿用 rtl。
3. 默认配色 clay，默认明暗 light。coop.theme.system 跟随系统明暗，实际组合通过 coop.theme.clay_light、clay_dark、blue_light 或 blue_dark 取词。coop.tools 对应内核工具 29–32。coop.featured 包含标题与 14 个常用动作。coop.toolbar 提供 36 个短标签，简繁中文均为两字，其他语言请按实际字宽布局。

## 校验

从项目根目录运行 `py -3 -B "resources/i18n/verify.py"`。可追加 `--source "源 i18n 目录"` 比对原清单和全部旧键，按英文源包核验占位符。校验器内含回退协议示例及断言，宿主接线由 UI 负责。
