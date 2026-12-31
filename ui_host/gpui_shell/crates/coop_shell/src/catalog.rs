// Purpose: 32 canonical ToolId catalog (1..=32), 5 module pages, and tool-map.json loader.
// Entry: ShellRoute, ModulePageId, ToolDescriptor, TOOL_CATALOG, ToolMapRegistry, resolve_tool_icon().
// Scope: L5 ui_host/gpui_shell registry aligned with kernel_contract.md and assets/icons/tool-map.json.
// Ownership: Single source of truth for N-03/N-04/N-05 tool metadata and icon lookup.
// Thread: Immutable static tables + OnceLock disk tool-map.json cache (Send+Sync).
// Failure: Missing disk tool-map.json transparently falls back to exact 32-key compiled map.

use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::OnceLock;

use crate::theme::IconTileTone;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum ModulePageId {
    Capture,
    Search,
    Translate,
    Input,
    Window,
}

impl ModulePageId {
    pub fn all() -> &'static [Self] {
        &[
            Self::Capture,
            Self::Search,
            Self::Translate,
            Self::Input,
            Self::Window,
        ]
    }

    pub fn id(self) -> &'static str {
        match self {
            Self::Search => "search",
            Self::Capture => "capture",
            Self::Input => "input",
            Self::Window => "window",
            Self::Translate => "translate",
        }
    }

    pub fn icon(self) -> &'static str {
        match self {
            Self::Search => "nav-search",
            Self::Capture => "nav-capture",
            Self::Input => "nav-input",
            Self::Window => "nav-window",
            Self::Translate => "tool-translate",
        }
    }

    pub fn title_zh(self) -> &'static str {
        match self {
            Self::Search => "全盘秒搜",
            Self::Capture => "截屏与贴图",
            Self::Input => "剪贴与输入",
            Self::Window => "分屏与手势",
            Self::Translate => "识字与翻译",
        }
    }

    pub fn title_i18n_key(self) -> &'static str {
        match self {
            Self::Search => "coop.shell.search",
            Self::Capture => "coop.shell.capture",
            Self::Input => "coop.shell.input",
            Self::Window => "coop.shell.window",
            Self::Translate => "coop.shell.translate",
        }
    }

    pub fn subtitle_zh(self) -> &'static str {
        match self {
            Self::Search => "查找文件、搜索正文、预览内容和管理待办事项",
            Self::Capture => "精准截图、标注、滚动长截图、贴图分组、自动运镜录屏、聚光灯与极速看图",
            Self::Input => "管理剪贴板、常用短语与按键",
            Self::Window => {
                "文件对话框跳转、鼠标手势、Lua 脚本、磁吸分屏、工作区、Alt+Tab 与占用解锁"
            }
            Self::Translate => "识别图片文字、提取表格与多源翻译",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum ShellRoute {
    Home,
    Module(ModulePageId),
    Settings,
}

impl ShellRoute {
    pub fn from_arg(arg: &str) -> Self {
        match arg.trim().to_ascii_lowercase().as_str() {
            "search" => Self::Module(ModulePageId::Search),
            "capture" => Self::Module(ModulePageId::Capture),
            "input" | "clipboard" => Self::Module(ModulePageId::Input),
            "window" | "gesture" | "devtools" | "dev" => Self::Module(ModulePageId::Window),
            "translate" | "ocr" => Self::Module(ModulePageId::Translate),
            "settings" | "appearance" => Self::Settings,
            _ => Self::Home,
        }
    }

    pub fn id(self) -> &'static str {
        match self {
            Self::Home => "home",
            Self::Module(m) => m.id(),
            Self::Settings => "settings",
        }
    }
}

#[derive(Debug, Clone, Copy)]
pub struct NavItemSpec {
    pub route: ShellRoute,
    pub label_zh: &'static str,
    pub i18n_key: &'static str,
    pub icon: &'static str,
}

pub const NAV_ITEMS: &[NavItemSpec] = &[
    NavItemSpec {
        route: ShellRoute::Home,
        label_zh: "首页",
        i18n_key: "coop.shell.home",
        icon: "nav-home",
    },
    NavItemSpec {
        route: ShellRoute::Module(ModulePageId::Capture),
        label_zh: "截屏与贴图",
        i18n_key: "coop.shell.capture",
        icon: "nav-capture",
    },
    NavItemSpec {
        route: ShellRoute::Module(ModulePageId::Search),
        label_zh: "全盘秒搜",
        i18n_key: "coop.shell.search",
        icon: "nav-search",
    },
    NavItemSpec {
        route: ShellRoute::Module(ModulePageId::Translate),
        label_zh: "识字与翻译",
        i18n_key: "coop.shell.translate",
        icon: "tool-translate",
    },
    NavItemSpec {
        route: ShellRoute::Module(ModulePageId::Input),
        label_zh: "剪贴与输入",
        i18n_key: "coop.shell.input",
        icon: "nav-input",
    },
    NavItemSpec {
        route: ShellRoute::Module(ModulePageId::Window),
        label_zh: "分屏与手势",
        i18n_key: "coop.shell.window",
        icon: "nav-window",
    },
    NavItemSpec {
        route: ShellRoute::Settings,
        label_zh: "设置",
        i18n_key: "coop.toolbar.settings",
        icon: "nav-settings",
    },
];

#[derive(Debug, Clone, Copy)]
pub struct ToolDescriptor {
    pub tool_id: u16,
    pub key: &'static str,
    pub domain: &'static str,
    pub name_zh: &'static str,
    pub name_en: &'static str,
    pub i18n_name_key: &'static str,
    pub subtitle_zh: &'static str,
    pub subtitle_en: &'static str,
    pub module_page: ModulePageId,
    pub fallback_icon_slug: &'static str,
    pub tone: IconTileTone,
    pub default_shortcut: &'static [&'static str],
    pub action_label_zh: &'static str,
    pub action_label_i18n: &'static str,
    pub default_enabled: bool,
}

impl ToolDescriptor {
    pub fn description(&self, locale: &crate::i18n::I18nCatalog) -> String {
        locale.tr(&format!("coop.descriptions.{}", self.key), self.subtitle_en)
    }
}

pub const TOOL_CATALOG: &[ToolDescriptor] = &[
    ToolDescriptor {
        tool_id: 1,
        key: "file_search",
        domain: "search_omni",
        name_zh: "文件搜索",
        name_en: "File Search",
        i18n_name_key: "nav.search",
        subtitle_zh: "按名称查找文件、应用和命令",
        subtitle_en: "Find files, apps and commands by name",
        module_page: ModulePageId::Search,
        fallback_icon_slug: "tool-omni-search",
        tone: IconTileTone::Blue,
        default_shortcut: &["Alt", "Space"],
        action_label_zh: "搜索文件",
        action_label_i18n: "coop.featured.file_search",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 2,
        key: "content_search",
        domain: "search_omni",
        name_zh: "文档全文检索",
        name_en: "Content Search",
        i18n_name_key: "search.syntaxCatContent",
        subtitle_zh: "在代码、PDF 和 Office 文档中查找文字",
        subtitle_en: "Find text in code, PDFs and Office documents",
        module_page: ModulePageId::Search,
        fallback_icon_slug: "tool-content-search",
        tone: IconTileTone::Green,
        default_shortcut: &["Ctrl", "Shift", "F"],
        action_label_zh: "全文检索",
        action_label_i18n: "coop.toolbar.search",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 3,
        key: "launcher",
        domain: "search_omni",
        name_zh: "命令与书签启动器",
        name_en: "Command Launcher",
        i18n_name_key: "coop.shell.launcher",
        subtitle_zh: "打开书签、执行命令或计算算式",
        subtitle_en: "Open bookmarks, run commands or do calculations",
        module_page: ModulePageId::Search,
        fallback_icon_slug: "tool-command-palette",
        tone: IconTileTone::Blue,
        default_shortcut: &["Ctrl", "K"],
        action_label_zh: "唤出启动器",
        action_label_i18n: "coop.featured.launch_main",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 4,
        key: "dialog_jump",
        domain: "file_dialog",
        name_zh: "文件对话框跳转",
        name_en: "Dialog Quick Jump",
        i18n_name_key: "nav.dialog_enhancer",
        subtitle_zh: "在打开或保存文件时快速切换到常用文件夹",
        subtitle_en: "Jump to a favorite folder in an Open or Save dialog",
        module_page: ModulePageId::Window,
        fallback_icon_slug: "tool-file-dialog",
        tone: IconTileTone::Amber,
        default_shortcut: &["Ctrl", "G"],
        action_label_zh: "测试跳转",
        action_label_i18n: "coop.toolbar.open",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 5,
        key: "quick_look",
        domain: "search_omni",
        name_zh: "空格极速预览",
        name_en: "QuickLook Preview",
        i18n_name_key: "search.menuQuickLook",
        subtitle_zh: "选中文件后按空格键预览内容",
        subtitle_en: "Select a file and press Space to preview it",
        module_page: ModulePageId::Search,
        fallback_icon_slug: "tool-quick-look",
        tone: IconTileTone::Blue,
        default_shortcut: &["Space"],
        action_label_zh: "空格预览",
        action_label_i18n: "coop.toolbar.open",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 6,
        key: "cli_mcp",
        domain: "search_omni",
        name_zh: "CLI 与本地 MCP",
        name_en: "CLI & Local MCP",
        i18n_name_key: "coop.shell.cli",
        subtitle_zh: "通过命令行或本地 MCP 客户端查询文件",
        subtitle_en: "Search files from a terminal or local MCP client",
        module_page: ModulePageId::Search,
        fallback_icon_slug: "tool-cli-mcp",
        tone: IconTileTone::Purple,
        default_shortcut: &["Ctrl", "Alt", "I"],
        action_label_zh: "检查通道",
        action_label_i18n: "coop.toolbar.open",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 7,
        key: "snip",
        domain: "capture_snip",
        name_zh: "区域截图",
        name_en: "Screen Capture",
        i18n_name_key: "nav.capture",
        subtitle_zh: "选择屏幕区域或窗口，截取并标注图片",
        subtitle_en: "Capture a region or window and mark up the image",
        module_page: ModulePageId::Capture,
        fallback_icon_slug: "tool-snip",
        tone: IconTileTone::Amber,
        default_shortcut: &["F1"],
        action_label_zh: "区域截图",
        action_label_i18n: "coop.featured.snip",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 8,
        key: "annotation",
        domain: "capture_snip",
        name_zh: "矢量标注与美化",
        name_en: "Vector Annotation",
        i18n_name_key: "tray.screenAnnotator",
        subtitle_zh: "绘制箭头、添加文字或遮盖敏感信息",
        subtitle_en: "Draw arrows, add text or obscure sensitive details",
        module_page: ModulePageId::Capture,
        fallback_icon_slug: "tool-annotation",
        tone: IconTileTone::Purple,
        default_shortcut: &["Ctrl", "Shift", "B"],
        action_label_zh: "打开标注",
        action_label_i18n: "coop.toolbar.edit",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 9,
        key: "scroll_capture",
        domain: "capture_scroll",
        name_zh: "滚动长截屏",
        name_en: "Scroll Capture",
        i18n_name_key: "capture.actionShortcutScrollCapture",
        subtitle_zh: "滚动页面，将多屏内容拼成一张长图",
        subtitle_en: "Scroll through a page to capture it as one image",
        module_page: ModulePageId::Capture,
        fallback_icon_slug: "tool-scroll-capture",
        tone: IconTileTone::Amber,
        default_shortcut: &["Ctrl", "Shift", "L"],
        action_label_zh: "滚动截图",
        action_label_i18n: "coop.toolbar.scroll",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 10,
        key: "pin",
        domain: "capture_pin",
        name_zh: "桌面悬浮贴图",
        name_en: "Desktop Pin",
        i18n_name_key: "coop.shell.pin",
        subtitle_zh: "将图片固定在其他窗口上方，方便对照",
        subtitle_en: "Keep an image above other windows for reference",
        module_page: ModulePageId::Capture,
        fallback_icon_slug: "tool-pin",
        tone: IconTileTone::Purple,
        default_shortcut: &["F3"],
        action_label_zh: "贴图置顶",
        action_label_i18n: "coop.toolbar.pin",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 11,
        key: "pin_groups",
        domain: "capture_pin",
        name_zh: "贴图分组",
        name_en: "Pin Groups",
        i18n_name_key: "tray.pinGroups",
        subtitle_zh: "按颜色整理贴图，找回最近删除的贴图",
        subtitle_en: "Organize pins by color and restore deleted pins",
        module_page: ModulePageId::Capture,
        fallback_icon_slug: "tool-pin-groups",
        tone: IconTileTone::Purple,
        default_shortcut: &["Ctrl", "Alt", "P"],
        action_label_zh: "管理分组",
        action_label_i18n: "coop.toolbar.pin",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 12,
        key: "ocr",
        domain: "ocr_translate",
        name_zh: "离线文字识别 OCR",
        name_en: "Offline OCR",
        i18n_name_key: "general.trayFeatureOcr",
        subtitle_zh: "从图片中提取文字和表格，无需联网",
        subtitle_en: "Extract text and tables from images offline",
        module_page: ModulePageId::Translate,
        fallback_icon_slug: "tool-ocr",
        tone: IconTileTone::Green,
        default_shortcut: &["Alt", "X"],
        action_label_zh: "提取文字",
        action_label_i18n: "coop.featured.ocr",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 13,
        key: "translate",
        domain: "ocr_translate",
        name_zh: "原位译图与划词翻译",
        name_en: "Translate & Overlay",
        i18n_name_key: "coop.featured.translate",
        subtitle_zh: "翻译选中的文字或直接在截图上查看译文",
        subtitle_en: "Translate selected text or view translations on a screenshot",
        module_page: ModulePageId::Translate,
        fallback_icon_slug: "tool-translate",
        tone: IconTileTone::Blue,
        default_shortcut: &["Alt", "T"],
        action_label_zh: "翻译选区",
        action_label_i18n: "coop.featured.translate",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 14,
        key: "recorder",
        domain: "capture_studio",
        name_zh: "无水印录屏",
        name_en: "Screen Recorder",
        i18n_name_key: "capture.tabRecording",
        subtitle_zh: "录制屏幕画面和声音",
        subtitle_en: "Record your screen with audio",
        module_page: ModulePageId::Capture,
        fallback_icon_slug: "tool-record-studio",
        tone: IconTileTone::Amber,
        default_shortcut: &["Ctrl", "Alt", "R"],
        action_label_zh: "录制屏幕",
        action_label_i18n: "coop.featured.recorder",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 15,
        key: "auto_zoom",
        domain: "capture_studio",
        name_zh: "自动缩放",
        name_en: "Auto-Zoom Studio",
        i18n_name_key: "recording.studioAutoZoom",
        subtitle_zh: "让画面跟随指针缩放，裁剪并导出视频",
        subtitle_en: "Follow the pointer with zoom, trim clips and export video",
        module_page: ModulePageId::Capture,
        fallback_icon_slug: "tool-auto-zoom",
        tone: IconTileTone::Purple,
        default_shortcut: &["Ctrl", "Alt", "Z"],
        action_label_zh: "打开演播室",
        action_label_i18n: "coop.toolbar.record",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 16,
        key: "spotlight",
        domain: "present_assist",
        name_zh: "双击 Ctrl 聚光灯",
        name_en: "Cursor Spotlight",
        i18n_name_key: "nav.spotlight",
        subtitle_zh: "双击 Ctrl 放大指针附近的内容",
        subtitle_en: "Press Ctrl twice to magnify the area around the pointer",
        module_page: ModulePageId::Capture,
        fallback_icon_slug: "tool-spotlight",
        tone: IconTileTone::Amber,
        default_shortcut: &["Ctrl", "Ctrl"],
        action_label_zh: "切换聚光灯",
        action_label_i18n: "coop.toolbar.open",
        default_enabled: false,
    },
    ToolDescriptor {
        tool_id: 17,
        key: "keycast",
        domain: "present_assist",
        name_zh: "按键显示",
        name_en: "Keystroke Display",
        i18n_name_key: "nav.keycast",
        subtitle_zh: "演示时在屏幕上显示按下的快捷键",
        subtitle_en: "Show keystrokes on screen during presentations",
        module_page: ModulePageId::Capture,
        fallback_icon_slug: "tool-keycast",
        tone: IconTileTone::Purple,
        default_shortcut: &["Ctrl", "Alt", "H"],
        action_label_zh: "切换回显",
        action_label_i18n: "coop.toolbar.open",
        default_enabled: false,
    },
    ToolDescriptor {
        tool_id: 18,
        key: "mouse_gesture",
        domain: "window_gesture",
        name_zh: "全局鼠标手势",
        name_en: "Mouse Gestures",
        i18n_name_key: "nav.gesture",
        subtitle_zh: "用鼠标手势执行操作，或在屏幕边缘滚动调节",
        subtitle_en: "Run actions with mouse gestures and edge scrolling",
        module_page: ModulePageId::Window,
        fallback_icon_slug: "tool-mouse-gesture",
        tone: IconTileTone::Blue,
        default_shortcut: &["Ctrl", "Alt", "G"],
        action_label_zh: "启用鼠标手势",
        action_label_i18n: "coop.toolbar.settings",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 19,
        key: "lua_automation",
        domain: "window_gesture",
        name_zh: "Lua 自动化脚本",
        name_en: "Lua Automation",
        i18n_name_key: "coop.shell.script",
        subtitle_zh: "用 Lua 脚本组合常用操作",
        subtitle_en: "Combine frequent actions in Lua scripts",
        module_page: ModulePageId::Window,
        fallback_icon_slug: "tool-lua-automation",
        tone: IconTileTone::Purple,
        default_shortcut: &["Ctrl", "Alt", "L"],
        action_label_zh: "打开脚本",
        action_label_i18n: "coop.toolbar.open",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 20,
        key: "clipboard",
        domain: "clipboard_input",
        name_zh: "剪贴板时间轴",
        name_en: "Clipboard History",
        i18n_name_key: "nav.clipboard",
        subtitle_zh: "查找复制过的内容，按顺序粘贴多条记录",
        subtitle_en: "Find copied items and paste them in sequence",
        module_page: ModulePageId::Input,
        fallback_icon_slug: "tool-clipboard",
        tone: IconTileTone::Blue,
        default_shortcut: &["Alt", "V"],
        action_label_zh: "唤出剪贴板",
        action_label_i18n: "coop.toolbar.paste",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 21,
        key: "text_expander",
        domain: "clipboard_input",
        name_zh: "短语展开器",
        name_en: "Text Expander",
        i18n_name_key: "nav.text_expander",
        subtitle_zh: "输入简短关键词，展开常用文字或日期",
        subtitle_en: "Expand short keywords into phrases or dates",
        module_page: ModulePageId::Input,
        fallback_icon_slug: "tool-phrase",
        tone: IconTileTone::Purple,
        default_shortcut: &["Ctrl", "Alt", "E"],
        action_label_zh: "管理短语",
        action_label_i18n: "coop.toolbar.edit",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 22,
        key: "keyboard_remap",
        domain: "window_gesture",
        name_zh: "键位重映射",
        name_en: "Keyboard Remapper",
        i18n_name_key: "nav.keyboard_remapper",
        subtitle_zh: "更改按键和快捷键的功能",
        subtitle_en: "Change what keys and shortcuts do",
        module_page: ModulePageId::Input,
        fallback_icon_slug: "tool-key-remap",
        tone: IconTileTone::Amber,
        default_shortcut: &["Ctrl", "Alt", "K"],
        action_label_zh: "启用键位映射",
        action_label_i18n: "coop.toolbar.edit",
        default_enabled: false,
    },
    ToolDescriptor {
        tool_id: 23,
        key: "snap_zones",
        domain: "window_gesture",
        name_zh: "双层磁吸分屏",
        name_en: "SnapZones Tiling",
        i18n_name_key: "coop.shell.snap",
        subtitle_zh: "自定义窗口分区，在多台显示器上排列窗口",
        subtitle_en: "Arrange windows in custom zones across displays",
        module_page: ModulePageId::Window,
        fallback_icon_slug: "tool-snap-zones",
        tone: IconTileTone::Green,
        default_shortcut: &["Win", "Alt", "Left"],
        action_label_zh: "启用磁吸分屏",
        action_label_i18n: "coop.toolbar.settings",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 24,
        key: "workspaces",
        domain: "window_gesture",
        name_zh: "桌面工作区快照",
        name_en: "Workspaces",
        i18n_name_key: "windowManager.tabWorkspaces",
        subtitle_zh: "保存并恢复多窗口布局",
        subtitle_en: "Save and restore window layouts",
        module_page: ModulePageId::Window,
        fallback_icon_slug: "tool-workspaces",
        tone: IconTileTone::Blue,
        default_shortcut: &["Ctrl", "Alt", "W"],
        action_label_zh: "切换工作区",
        action_label_i18n: "coop.toolbar.open",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 25,
        key: "alt_tab",
        domain: "window_gesture",
        name_zh: "窗口切换",
        name_en: "Window Switcher",
        i18n_name_key: "coop.shell.switcher",
        subtitle_zh: "使用 Alt+Tab 在打开的窗口间切换",
        subtitle_en: "Switch between open windows with Alt+Tab",
        module_page: ModulePageId::Window,
        fallback_icon_slug: "tool-alt-tab",
        tone: IconTileTone::Purple,
        default_shortcut: &["Alt", "Tab"],
        action_label_zh: "启用窗口切换",
        action_label_i18n: "coop.toolbar.settings",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 26,
        key: "photo_viewer",
        domain: "photo_viewer",
        name_zh: "图片查看器",
        name_en: "Photo Viewer",
        i18n_name_key: "coop.shell.viewer",
        subtitle_zh: "查看照片和插图，支持 RAW、PSD、HEIC 等格式",
        subtitle_en: "View photos and artwork including RAW, PSD and HEIC files",
        module_page: ModulePageId::Capture,
        fallback_icon_slug: "tool-photo-viewer",
        tone: IconTileTone::Blue,
        default_shortcut: &["Ctrl", "Shift", "I"],
        action_label_zh: "启动看图器",
        action_label_i18n: "coop.toolbar.open",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 27,
        key: "file_locksmith",
        domain: "file_dialog",
        name_zh: "文件占用解锁",
        name_en: "File Locksmith",
        i18n_name_key: "nav.file_locksmith",
        subtitle_zh: "查找正在使用文件的应用，解除文件占用",
        subtitle_en: "Find which app is using a file and release the lock",
        module_page: ModulePageId::Window,
        fallback_icon_slug: "tool-locksmith",
        tone: IconTileTone::Amber,
        default_shortcut: &["Ctrl", "Alt", "U"],
        action_label_zh: "检查占用",
        action_label_i18n: "coop.toolbar.open",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 28,
        key: "todo_sync",
        domain: "todo_sync",
        name_zh: "待办与加密同步",
        name_en: "To Do & Sync",
        i18n_name_key: "coop.shell.todo",
        subtitle_zh: "管理待办事项，使用加密备份同步设置",
        subtitle_en: "Manage tasks and sync settings with encrypted backups",
        module_page: ModulePageId::Search,
        fallback_icon_slug: "tool-todo",
        tone: IconTileTone::Green,
        default_shortcut: &["Alt", "Shift", "D"],
        action_label_zh: "打开待办",
        action_label_i18n: "coop.toolbar.open",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 29,
        key: "color_picker",
        domain: "dev_inspector",
        name_zh: "屏幕取色器",
        name_en: "Color Picker",
        i18n_name_key: "coop.tools.color_picker",
        subtitle_zh: "拾取屏幕上的颜色，复制色值或检查对比度",
        subtitle_en: "Sample a screen color, copy its value or check contrast",
        module_page: ModulePageId::Capture,
        fallback_icon_slug: "tool-color-picker",
        tone: IconTileTone::Purple,
        default_shortcut: &["Win", "Shift", "C"],
        action_label_zh: "拾取颜色",
        action_label_i18n: "coop.featured.color_picker",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 30,
        key: "port_process_killer",
        domain: "dev_inspector",
        name_zh: "端口与进程",
        name_en: "Ports & Processes",
        i18n_name_key: "coop.tools.port_process_killer",
        subtitle_zh: "查看占用端口的进程并选择是否结束它",
        subtitle_en: "See which process is using a port and decide whether to stop it",
        module_page: ModulePageId::Window,
        fallback_icon_slug: "tool-port-killer",
        tone: IconTileTone::Amber,
        default_shortcut: &["Ctrl", "Alt", "Shift", "K"],
        action_label_zh: "查看端口",
        action_label_i18n: "coop.featured.view_ports",
        default_enabled: true,
    },
    ToolDescriptor {
        tool_id: 31,
        key: "awake_night_dimmer",
        domain: "dev_inspector",
        name_zh: "保持唤醒与护眼暗屏",
        name_en: "Awake & Night Dimmer",
        i18n_name_key: "coop.tools.awake_night_dimmer",
        subtitle_zh: "设置保持唤醒的时长，或调暗屏幕",
        subtitle_en: "Keep the computer awake for a set time or dim the screen",
        module_page: ModulePageId::Window,
        fallback_icon_slug: "tool-awake-dimmer",
        tone: IconTileTone::Purple,
        default_shortcut: &["Ctrl", "Alt", "A"],
        action_label_zh: "保持唤醒",
        action_label_i18n: "coop.featured.keep_awake",
        default_enabled: false,
    },
    ToolDescriptor {
        tool_id: 32,
        key: "audio_clean_paste",
        domain: "dev_inspector",
        name_zh: "音频速切与净化粘贴",
        name_en: "Audio Switch & Clean Paste",
        i18n_name_key: "coop.tools.audio_clean_paste",
        subtitle_zh: "切换音频输出、静音麦克风或粘贴纯净文本",
        subtitle_en: "Switch audio output, mute the microphone or paste clean text",
        module_page: ModulePageId::Input,
        fallback_icon_slug: "tool-audio-switch",
        tone: IconTileTone::Green,
        default_shortcut: &["Ctrl", "Shift", "V"],
        action_label_zh: "切换音频输出",
        action_label_i18n: "coop.featured.switch_output",
        default_enabled: true,
    },
];

static DISK_TOOL_MAP: OnceLock<HashMap<String, String>> = OnceLock::new();

fn find_tool_map_path() -> Option<PathBuf> {
    if let Ok(exe) = std::env::current_exe() {
        if let Some(dir) = exe.parent() {
            for anc in dir.ancestors().take(7) {
                let p = anc.join("assets").join("icons").join("tool-map.json");
                if p.is_file() {
                    return Some(p);
                }
            }
        }
    }
    if let Ok(cwd) = std::env::current_dir() {
        for anc in cwd.ancestors().take(6) {
            let p = anc.join("assets").join("icons").join("tool-map.json");
            if p.is_file() {
                return Some(p);
            }
        }
    }
    None
}

/// Loads `assets/icons/tool-map.json` once and caches the 32-key -> SVG slug mapping.
pub fn loaded_tool_map() -> &'static HashMap<String, String> {
    DISK_TOOL_MAP.get_or_init(|| {
        if let Some(path) = find_tool_map_path() {
            if let Ok(bytes) = std::fs::read(&path) {
                if let Ok(map) = serde_json::from_slice::<HashMap<String, String>>(&bytes) {
                    if !map.is_empty() {
                        return map;
                    }
                }
            }
        }
        TOOL_CATALOG
            .iter()
            .map(|t| (t.key.to_string(), t.fallback_icon_slug.to_string()))
            .collect()
    })
}

pub fn resolve_tool_icon(tool_key: &str) -> String {
    if let Some(slug) = loaded_tool_map().get(tool_key) {
        return slug.clone();
    }
    find_tool_by_key(tool_key)
        .map(|t| t.fallback_icon_slug.to_string())
        .unwrap_or_else(|| "nav-settings".to_string())
}

pub fn find_tool_by_key(key: &str) -> Option<&'static ToolDescriptor> {
    TOOL_CATALOG.iter().find(|t| t.key == key)
}

#[cfg(test)]
pub fn find_tool_by_id(tool_id: u16) -> Option<&'static ToolDescriptor> {
    TOOL_CATALOG.iter().find(|t| t.tool_id == tool_id)
}

pub fn route_index(route: ShellRoute) -> usize {
    NAV_ITEMS
        .iter()
        .position(|item| item.route == route)
        .unwrap_or(0)
}

pub fn tools_for_module(module: ModulePageId) -> Vec<&'static ToolDescriptor> {
    TOOL_CATALOG
        .iter()
        .filter(|tool| tool.module_page == module)
        .collect()
}

pub const FEATURED_HOME_TOOL_KEYS: &[&str] = &["snip", "file_search"];

#[cfg(test)]
pub fn featured_home_tools() -> Vec<&'static ToolDescriptor> {
    FEATURED_HOME_TOOL_KEYS
        .iter()
        .filter_map(|k| find_tool_by_key(k))
        .collect()
}

pub fn filter_tools(query: &str) -> Vec<&'static ToolDescriptor> {
    let q = query.trim().to_ascii_lowercase();
    if q.is_empty() {
        return TOOL_CATALOG.iter().collect();
    }
    TOOL_CATALOG
        .iter()
        .filter(|tool| {
            tool.name_zh.to_ascii_lowercase().contains(&q)
                || tool.name_en.to_ascii_lowercase().contains(&q)
                || tool.subtitle_zh.to_ascii_lowercase().contains(&q)
                || tool.subtitle_en.to_ascii_lowercase().contains(&q)
                || tool.key.to_ascii_lowercase().contains(&q)
                || tool.domain.to_ascii_lowercase().contains(&q)
                || tool
                    .default_shortcut
                    .iter()
                    .any(|k| k.to_ascii_lowercase().contains(&q))
        })
        .collect()
}
