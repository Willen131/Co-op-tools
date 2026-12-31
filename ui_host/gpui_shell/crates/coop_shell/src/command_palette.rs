// Purpose: Ctrl+K modal command palette state, fuzzy filtering, and execution dispatch.
// Entry: CommandPaletteState, PaletteEntry, PaletteAction.
// Scope: L5 ui_host/gpui_shell quick-launch, route-jump, and theme-switch command palette.
// Ownership: Owned by CoopShellView on UI-Thread; filtering logic is pure & unit-tested.
// Thread: UI-Thread for state mutation; pure search methods are Send+Sync.
// Failure: Clamps selection index safely on empty or shrinking result sets.

use crate::catalog::{resolve_tool_icon, ShellRoute, TOOL_CATALOG};
use crate::i18n::I18nCatalog;
use crate::theme::{ColorSchemeMode, ThemeVariant};
use std::sync::Arc;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum PaletteAction {
    LaunchTool(&'static str),
    Navigate(ShellRoute),
    CopyResult(String),
    SetVariant(ThemeVariant),
    SetColorMode(ColorSchemeMode),
}

#[derive(Debug, Clone)]
pub struct PaletteEntry {
    pub id: String,
    pub title: String,
    pub subtitle: String,
    pub icon: String,
    pub shortcut: &'static [&'static str],
    pub action: PaletteAction,
}

#[derive(Debug, Clone)]
pub struct CommandPaletteState {
    pub i18n: Arc<I18nCatalog>,
    default_entries: Arc<[PaletteEntry]>,
    pub open: bool,
    pub query: String,
    pub selected_index: usize,
    pub previous_index: usize,
}

impl Default for CommandPaletteState {
    fn default() -> Self {
        Self::localized(Arc::new(I18nCatalog::default()))
    }
}

impl CommandPaletteState {
    pub fn localized(i18n: Arc<I18nCatalog>) -> Self {
        let default_entries = Self::build_default_entries(&i18n);
        Self {
            i18n,
            default_entries,
            open: false,
            query: String::new(),
            selected_index: 0,
            previous_index: 0,
        }
    }

    pub fn set_i18n(&mut self, i18n: Arc<I18nCatalog>) {
        self.default_entries = Self::build_default_entries(&i18n);
        self.i18n = i18n;
    }

    fn build_default_entries(i18n: &I18nCatalog) -> Arc<[PaletteEntry]> {
        let mut out = Vec::with_capacity(TOOL_CATALOG.len() + 6);
        for tool in TOOL_CATALOG {
            out.push(PaletteEntry {
                id: format!("tool-{}", tool.key),
                title: i18n.tr(tool.i18n_name_key, tool.name_en),
                subtitle: i18n.text(tool.module_page.title_i18n_key()),
                icon: resolve_tool_icon(tool.key),
                shortcut: tool.default_shortcut,
                action: PaletteAction::LaunchTool(tool.key),
            });
        }
        let builtins = [
            ("coop.toolbar.settings", "nav.settings", "nav-settings", PaletteAction::Navigate(ShellRoute::Settings)),
            ("coop.theme.clay", "coop.theme.palette", "tool-color-picker", PaletteAction::SetVariant(ThemeVariant::Clay)),
            ("coop.theme.blue", "coop.theme.palette", "tool-color-picker", PaletteAction::SetVariant(ThemeVariant::Blue)),
            ("coop.theme.light", "coop.theme.mode", "act-theme-sun", PaletteAction::SetColorMode(ColorSchemeMode::Light)),
            ("coop.theme.dark", "coop.theme.mode", "act-theme-moon", PaletteAction::SetColorMode(ColorSchemeMode::Dark)),
            ("coop.theme.system", "coop.theme.mode", "nav-window", PaletteAction::SetColorMode(ColorSchemeMode::System)),
        ];
        for (idx, (name, detail, icon, action)) in builtins.into_iter().enumerate() {
            out.push(PaletteEntry {
                id: format!("builtin-{idx}"),
                title: i18n.text(name),
                subtitle: i18n.text(detail),
                icon: icon.into(),
                shortcut: &[],
                action,
            });
        }
        Arc::from(out)
    }

    pub fn open_fresh(&mut self) {
        self.open = true;
        self.query.clear();
        self.previous_index = 0;
        self.selected_index = 0;
    }

    pub fn close(&mut self) {
        self.open = false;
        self.query.clear();
        self.previous_index = 0;
        self.selected_index = 0;
    }

    pub fn push_str(&mut self, text: &str) {
        self.query.push_str(text);
        self.previous_index = 0;
        self.selected_index = 0;
    }

    pub fn backspace(&mut self) {
        self.query.pop();
        self.previous_index = 0;
        self.selected_index = 0;
    }

    pub fn move_selection(&mut self, delta: isize) {
        let len = self.entries().len();
        if len == 0 {
            self.previous_index = 0;
            self.selected_index = 0;
            return;
        }
        self.previous_index = self.selected_index;
        let next = (self.selected_index as isize + delta).rem_euclid(len as isize);
        self.selected_index = next as usize;
    }
}

fn tool_pinyin_aliases(key: &str) -> &'static str {
    match key {
        "file_search" => "wjss ss qpss wenjiansousuo sousuo",
        "content_search" => "qwjs zwss wdqw quanwenjiansuo zhengwensousuo",
        "launcher" => "qdq mlqdq qidongqi mingling",
        "dialog_jump" => "dhk kt tz duihuakuang kuaitiao tiaozhuan",
        "quick_look" => "kgyl yl konggeyulan yulan",
        "cli_mcp" => "mlh mcp minglinghang jiekou",
        "snip" => "jt qyjt jp jietu quyujietu jieping",
        "annotation" => "bz slbz mh biaozhu meihua",
        "scroll_capture" => "cjt gdjt gdcjp changjietu gundongjietu",
        "pin" => "tt zmtt xftt tietu zhuomiantietu",
        "pin_groups" => "ttfz fz tietufenzu fenzu",
        "ocr" => "sz wzsb lxsz shizi wenzishibie",
        "translate" => "fy ywyt hcfy fanyi yitu huacifanyi",
        "recorder" => "lp lpm wyslp luping luzhi",
        "auto_zoom" => "yj zdyj zdsf ybs yunjing zidongsuofang yanboshi",
        "spotlight" => "jgd sjctrl juguangdeng",
        "keycast" => "ajhx ajxs anjianhuixian anjianxianshi",
        "mouse_gesture" => "sbss ss shubiaoshoushi shoushi",
        "lua_automation" => "jb zdhh lua jiaoben zidonghua",
        "clipboard" => "jtb sjz jiantieban shijianzhou",
        "text_expander" => "dy kjdy dyzk duanyu kuaijieduanyu",
        "keyboard_remap" => "jwys ajys gj jianweiyingshe anjianyingshe gaijian",
        "snap_zones" => "fp cxfp fenping cixifenping",
        "workspaces" => "gzq kz gongzuoqu kuaizhao",
        "alt_tab" => "ckqh qh chuangkouqiehuan",
        "photo_viewer" => "kt tpckq kantu tupianchakanqi",
        "file_locksmith" => "js wjzyjs jiesuo wenjianzhanyong",
        "todo_sync" => "db jmtb daiban tongbu",
        "color_picker" => "qs pmqsq quse pingmuquseqi",
        "port_process_killer" => "dk jc dkyjc duankou jincheng",
        "awake_night_dimmer" => "hx bchx ap hyap huanxing anping fangxiumian",
        "audio_clean_paste" => "yp jhzt cwb yinpin jinghuazhantie chunwenben",
        _ => "",
    }
}

fn builtin_pinyin_aliases(name: &str) -> &'static str {
    match name {
        "coop.theme.clay" => "ttnc zt psp taotunuancheng zhuti peise",
        "coop.theme.blue" => "wrysbl hfl zt lan zhuti peise",
        "coop.theme.light" => "qs qsm qianse liangse",
        "coop.theme.dark" => "ss as ssm shense anse",
        "coop.theme.system" => "gsxt zd gensuixitong zidong",
        "coop.toolbar.settings" => "sz xtsz kjj shezhi kuaijiejian",
        _ => "",
    }
}

impl CommandPaletteState {
    pub fn entries_arc(&self) -> Arc<[PaletteEntry]> {
        if self.query.trim().is_empty() {
            return Arc::clone(&self.default_entries);
        }
        Arc::from(self.entries())
    }

    pub fn entries(&self) -> Vec<PaletteEntry> {
        let q = self.query.trim().to_lowercase();
        if q.is_empty() {
            return self.default_entries.to_vec();
        }
        let matches = |s: &str| s.to_lowercase().contains(&q);
        let mut out = Vec::new();
        if let Some(answer) = crate::views::search::engine::evaluate_inline_math(&q) {
            out.push(PaletteEntry {
                id: "calculation".into(),
                title: format!("{} = {answer}", self.query.trim().trim_start_matches('=').trim()),
                subtitle: self.i18n.text("common.copy"),
                icon: "tool-calculator".into(),
                shortcut: &["Enter"],
                action: PaletteAction::CopyResult(answer),
            });
        }
        for tool in TOOL_CATALOG {
            let title = self.i18n.tr(tool.i18n_name_key, tool.name_en);
            let subtitle = self.i18n.text(tool.module_page.title_i18n_key());
            if [
                title.as_str(),
                subtitle.as_str(),
                tool.key,
                tool.name_zh,
                tool.name_en,
                tool.subtitle_zh,
                tool.subtitle_en,
                tool.domain,
                tool_pinyin_aliases(tool.key),
            ]
            .into_iter()
            .any(matches)
                || matches(&tool.default_shortcut.join("+"))
            {
                out.push(PaletteEntry {
                    id: format!("tool-{}", tool.key),
                    title,
                    subtitle,
                    icon: resolve_tool_icon(tool.key),
                    shortcut: tool.default_shortcut,
                    action: PaletteAction::LaunchTool(tool.key),
                });
            }
        }
        let builtins = [
            ("coop.toolbar.settings", "nav.settings", "nav-settings", "settings", PaletteAction::Navigate(ShellRoute::Settings)),
            ("coop.theme.clay", "coop.theme.palette", "tool-color-picker", "theme clay", PaletteAction::SetVariant(ThemeVariant::Clay)),
            ("coop.theme.blue", "coop.theme.palette", "tool-color-picker", "theme blue", PaletteAction::SetVariant(ThemeVariant::Blue)),
            ("coop.theme.light", "coop.theme.mode", "act-theme-sun", "light", PaletteAction::SetColorMode(ColorSchemeMode::Light)),
            ("coop.theme.dark", "coop.theme.mode", "act-theme-moon", "dark", PaletteAction::SetColorMode(ColorSchemeMode::Dark)),
            ("coop.theme.system", "coop.theme.mode", "nav-window", "system", PaletteAction::SetColorMode(ColorSchemeMode::System)),
        ];
        for (idx, (name, detail, icon, alias, action)) in builtins.into_iter().enumerate() {
            let title = self.i18n.text(name);
            let subtitle = self.i18n.text(detail);
            let settings_match = name == "coop.toolbar.settings"
                && !q.is_empty()
                && [
                    "general.language", "nav.hotkeys", "coop.shell.appearance",
                    "coop.shell.privacy", "coop.shell.integration",
                ]
                .iter()
                .any(|key| matches(&self.i18n.text(key)));
            if settings_match || matches(&title) || matches(&subtitle) || matches(alias) || matches(builtin_pinyin_aliases(name)) {
                out.push(PaletteEntry {
                    id: format!("builtin-{idx}"),
                    title,
                    subtitle,
                    icon: icon.into(),
                    shortcut: &[],
                    action,
                });
            }
        }
        out
    }

    pub fn selected_action(&self) -> Option<PaletteAction> {
        let list = self.entries();
        let idx = self.selected_index.min(list.len().saturating_sub(1));
        list.get(idx).map(|e| e.action.clone())
    }
}

#[test]
fn palette_places_tools_before_themes_and_matches_pinyin_initials() {
    let mut palette = CommandPaletteState::default();
    palette.open_fresh();
    let all = palette.entries();
    assert_eq!(all.len(), TOOL_CATALOG.len() + 6);
    assert!(matches!(all[0].action, PaletteAction::LaunchTool(_)));
    assert!(matches!(all[TOOL_CATALOG.len()].action, PaletteAction::Navigate(ShellRoute::Settings)));
    for (query, expected) in [("jt", "snip"), ("jtb", "clipboard"), ("gzq", "workspaces"), ("qs", "color_picker")] {
        palette.open_fresh();
        palette.push_str(query);
        assert!(
            palette.entries().iter().any(|e| e.action == PaletteAction::LaunchTool(expected)),
            "pinyin query {query} should match {expected}"
        );
    }
}

#[test]
fn calculation_copies_value_and_selection_wraps() {
    let mut palette = CommandPaletteState::default();
    palette.open_fresh();
    palette.push_str("= 12 * (4 + 2)");
    assert_eq!(palette.entries()[0].title, "12 * (4 + 2) = 72");
    assert_eq!(
        palette.selected_action(),
        Some(PaletteAction::CopyResult("72".into()))
    );
    palette.open_fresh();
    palette.push_str("=1/0");
    assert_eq!(palette.selected_action(), None);
    palette.open_fresh();
    palette.move_selection(-1);
    assert_eq!(palette.selected_index + 1, palette.entries().len());
    palette.move_selection(1);
    assert_eq!(palette.selected_index, 0);
}
