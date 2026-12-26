// Purpose: Segmented workbenches and live module options.
// Entry: render_module_page.
// Scope: Five pages covering the complete tool catalog.
// Ownership: CoopShellView owns page state and application commands.
// Thread: GPUI UI thread only.
// Failure: The shell reports rejected configuration changes or failed host requests.
use crate::assets::coop_icon;
use crate::catalog::{
    resolve_tool_icon, tools_for_module, ModulePageId, ShellRoute, ToolDescriptor,
};
use crate::primitives::{
    button::{estimate_single_line_width_px, measure_keycap_row_width_px, measure_shortcut_button_min_width_px},
    coop_button, coop_clipped_list_container,
    coop_inset_divider_rtl, coop_keycap, coop_list_row_rtl, button::segmented_with_padding,
    coop_shortcut_button, coop_switch, ButtonKind,
};
use crate::shell_view::CoopShellView;
use crate::theme::CoopThemeTokens;
use crate::typography::{cached_mono_font, tabular_num_features, CoopTypographyExt};
use crate::views::{home, localized_action_label, localized_tool_name};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, px, relative, Context, Div, InteractiveElement, IntoElement, ParentElement, SharedString,
    StatefulInteractiveElement as _, Styled as _, Window,
};

fn tab_label(tool: &ToolDescriptor) -> &'static str {
    match tool.key {
        "file_search" => "文件搜索",
        "content_search" => "正文搜索",
        "launcher" => "启动器",
        "dialog_jump" => "对话框跳转",
        "quick_look" => "预览",
        "cli_mcp" => "命令行接口",
        "snip" => "区域截屏",
        "annotation" => "标注",
        "scroll_capture" => "长截屏",
        "pin" => "贴图",
        "pin_groups" => "分组",
        "ocr" => "离线识字",
        "translate" => "多源翻译",
        "recorder" => "录屏",
        "auto_zoom" => "自动运镜",
        "spotlight" => "聚光灯",
        "keycast" => "按键回显",
        "mouse_gesture" => "鼠标手势",
        "lua_automation" => "脚本",
        "clipboard" => "剪贴板",
        "text_expander" => "快捷短语",
        "keyboard_remap" => "按键映射",
        "snap_zones" => "磁吸分屏",
        "workspaces" => "工作区",
        "alt_tab" => "窗口切换",
        "photo_viewer" => "看图",
        "file_locksmith" => "文件解锁",
        "todo_sync" => "待办",
        "color_picker" => "取色",
        "port_process_killer" => "端口进程",
        "awake_night_dimmer" => "唤醒与暗屏",
        "audio_clean_paste" => "音频与粘贴",
        _ => tool.name_zh,
    }
}

fn tips(key: &str) -> [&'static str; 3] {
    match key {
        "file_search" => [
            "输入文件名或拼音首字母",
            "用 ↑ ↓ 选择匹配的结果",
            "按空格预览，按 Enter 打开",
        ],
        "content_search" => [
            "输入需要查找的原文片段",
            "在结果中核对文件与匹配位置",
            "打开文档查看上下文",
        ],
        "launcher" => ["输入应用名或命令", "用 ↑ ↓ 选择目标", "按 Enter 启动"],
        "quick_look" => ["选中一个本地文件", "按空格查看内容", "按 Esc 收起预览"],
        "snip" => [
            "移动鼠标吸附窗口边缘",
            "拖动选区或四角微调范围",
            "用工具条标注、贴图或复制",
        ],
        "annotation" => [
            "框选需要说明的区域",
            "选择箭头、文字或画笔",
            "调整颜色和粗细后保存",
        ],
        "scroll_capture" => [
            "框选可滚动的内容区域",
            "向下滚动，保持窗口位置不变",
            "检查拼接结果并完成截屏",
        ],
        "pin" | "pin_groups" => [
            "框选要对照的内容",
            "选择贴图，拖至参考位置",
            "悬停右上角调整透明度或复制",
        ],
        "recorder" | "auto_zoom" => ["选好录制区域", "开始录制，按需暂停", "完成后检查录制文件"],
        "ocr" => [
            "框选文字或打开本地图片",
            "核对识别结果并合并换行",
            "复制全部文字或表格",
        ],
        "translate" => [
            "选中文字或识别图片",
            "选择目标语言并翻译",
            "对照译文或在原图查看",
        ],
        "clipboard" => [
            "按内容类型筛选记录",
            "搜索关键字，收藏常用项",
            "选中记录并粘贴到目标窗口",
        ],
        "text_expander" => [
            "在短语页添加触发词",
            "输入替换内容并检查预览",
            "保存后在输入框键入触发词",
        ],
        "snap_zones" => [
            "按住 Shift 拖动窗口",
            "移至目标分区高亮位置",
            "松开鼠标完成分屏",
        ],
        "mouse_gesture" => ["按住鼠标右键", "沿已绑定的轨迹移动", "松开右键执行动作"],
        "workspaces" => [
            "打开工作区切换器",
            "在九宫格中定位工作区",
            "点击对应编号切换",
        ],
        "color_picker" => [
            "在右侧试选颜色格式",
            "移动放大镜对准目标像素",
            "确认取色并粘贴色值",
        ],
        _ => [
            "确认下方开关已开启",
            "用右上角按钮或快捷键呼出",
            "在工具窗口中完成操作",
        ],
    }
}

fn snap_zones_trigger_hint(code: &str) -> &'static str {
    match code {
        "zh" => "Shift + 拖动窗口",
        "zh-TW" => "Shift + 拖動視窗",
        "ja" => "Shift + ドラッグ",
        "ko" => "Shift + 창 드래그",
        "de" => "Shift + Ziehen",
        "fr" => "Shift + Glisser",
        "es" => "Shift + Arrastrar",
        "it" => "Shift + Trascina",
        "pt-BR" => "Shift + Arrastar",
        "ru" => "Shift + Перетащить",
        "pl" => "Shift + Przeciągnij",
        "tr" => "Shift + Sürükle",
        "vi" => "Shift + Kéo cửa sổ",
        "id" => "Shift + Seret",
        "ar" => "Shift + سحب النافذة",
        _ => "Shift + Drag",
    }
}

impl CoopShellView {
    fn module_segments(
        &self,
        module: ModulePageId,
        tools: &[&ToolDescriptor],
        t: &CoopThemeTokens,
        window: &Window,
        cx: &mut Context<Self>,
    ) -> Div {
        let selected = self.page_state.active_tool.min(tools.len() - 1);
        let key = tools[selected].key;
        let editable = crate::hotkeys::SECTIONS.contains(&key);
        let rtl = self.i18n.is_rtl();
        let trigger_label = |tool_key: &str| {
            let keys = self.settings.intended_shortcut_for(tool_key);
            if tool_key == "snap_zones" {
                snap_zones_trigger_hint(self.i18n.code()).to_owned()
            } else if keys.is_empty() {
                self.i18n.text("general.shortcutDisabled")
            } else {
                keys.join(" + ")
            }
        };
        let label = if self.edit_hotkey == Some(key) {
            self.i18n.text("capture.pressToBind")
        } else {
            trigger_label(key)
        };
        let (hover, press, focus) = (t.hover, t.press, t.text_2);
        // Allocate the same trigger slot across all tabs, including unassigned shortcuts.
        let trigger_title = self.i18n.text("coop.shell.trigger");
        let key_width = tools
            .iter()
            .map(|tool| measure_keycap_row_width_px(&[trigger_label(tool.key).as_str()]))
            .fold(0.0_f32, f32::max);
        let trigger_width = estimate_single_line_width_px(&trigger_title, 12.) + key_width + 20.;
        let trigger = div()
            .flex()
            .min_w(px(trigger_width))
            .justify_between()
            .flex_shrink_0()
            .items_center()
            .gap(px(8.))
            .when(rtl, |d| d.flex_row_reverse())
            .child(
                div()
                    .text_caption_regular()
                    .text_color(t.text_2)
                    .child(trigger_title),
            )
            .child(
                div()
                    .id("module-rebind")
                    .p(px(4.))
                    .rounded(px(t.radius_control))
                    .when(editable, |d| {
                        d.cursor_pointer()
                            .tab_index(0)
                            .hover(move |d| d.bg(hover))
                            .active(move |d| d.bg(press))
                            .focus_visible(move |d| d.border_1().border_color(focus))
                            .on_click(cx.listener(move |this, _, window, cx| {
                                this.begin_shortcut(key, window, cx)
                            }))
                    })
                    .child(coop_keycap(label, t, false)),
            );
        let labels: Vec<_> = tools
            .iter()
            .map(|tool| {
                if self.i18n.code() == "zh" {
                    tab_label(tool).to_owned()
                } else {
                    localized_tool_name(tool, &self.i18n)
                }
            })
            .collect();
        let available = (f32::from(window.viewport_size().width) - 332.).max(210.);
        let label_width: f32 = labels
            .iter()
            .map(|s| estimate_single_line_width_px(s, 13.))
            .sum();
        let ideal_padding = if tools.len() >= 9 { 8. } else { 12. };
        let padding = ((available - trigger_width - label_width - 12.) / (2. * labels.len() as f32))
            .clamp(5., ideal_padding);
        let mut row = div()
            .flex()
            .flex_wrap()
            .when(rtl, |d| d.flex_row_reverse())
            .gap(px(8.))
            .items_center()
            .justify_between()
            .w_full();
        // Break long translated tool sets into visible rows, without an overflow menu.
        let mut start = 0;
        while start < labels.len() {
            let mut end = start;
            let mut width = 4.;
            while end < labels.len() {
                let next = estimate_single_line_width_px(&labels[end], 13.) + 2. * padding;
                if end > start && width + next > available {
                    break;
                }
                width += next;
                end += 1;
            }
            let visible: Vec<_> = labels[start..end].iter().map(String::as_str).collect();
            let offset = start;
            let active = if (start..end).contains(&selected) {
                selected - start
            } else {
                usize::MAX
            };
            row = row.child(segmented_with_padding(
                SharedString::from(format!("tabs-{}-{start}", module.id())),
                &visible,
                active,
                t,
                padding,
                cx.listener(move |this, index: &usize, _, cx| {
                    this.page_state.active_tool = offset + *index;
                    this.page_state.preview_step = 0;
                    this.edit_hotkey = None;
                    cx.notify();
                }),
            ));
            start = end;
        }
        row.child(trigger)
    }

    fn tool_workbench(
        &self,
        tool: &'static ToolDescriptor,
        t: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> Div {
        let rtl = self.i18n.is_rtl();
        let step = self.page_state.preview_step;
        let steps = if self.i18n.code() == "zh" {
            tips(tool.key).map(String::from)
        } else {
            [
                tool.description(&self.i18n),
                format!(
                    "{}  {}",
                    self.i18n.text("coop.shell.trigger"),
                    self.settings.intended_shortcut_for(tool.key).join(" + ")
                ),
                localized_action_label(tool, &self.i18n),
            ]
        };
        let mut left = div()
            .flex()
            .flex_col()
            .justify_center()
            .w(relative(7. / 12.))
            .min_w_0()
            .p(px(14.))
            .gap(px(4.));
        for (i, msg) in steps.into_iter().enumerate() {
            let (hover, press, focus) = (t.hover, t.press, t.tile);
            left = left.child(
                div()
                    .id(("preview-step", i))
                    .tab_index(0)
                    .cursor_pointer()
                    .flex()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .gap(px(14.))
                    .rounded(px(t.radius_control))
                    .px(px(10.))
                    .py(px(8.))
                    .text_ui_regular()
                    .when(i == step, |d| d.bg(t.tile))
                    .hover(move |d| d.bg(hover))
                    .active(move |d| d.bg(press))
                    .focus_visible(move |d| d.bg(focus))
                    .child(
                        div()
                            .font_family(cached_mono_font())
                            .font_features(tabular_num_features())
                            .text_color(t.text_2)
                            .child(format!("{:02}", i + 1)),
                    )
                    .child(div().flex_1().min_w_0().child(msg))
                    .on_click(cx.listener(move |this, _, _, cx| {
                        this.page_state.preview_step = i;
                        cx.notify();
                    })),
            );
        }
        let key = tool.key;
        let mut preview = div()
            .flex()
            .flex_1()
            .min_w_0()
            .min_h(px(168.))
            .flex_col()
            .gap(px(12.))
            .items_center()
            .justify_center()
            .bg(t.hover)
            .overflow_hidden()
            .when(rtl, |d| d.border_r_1())
            .when(!rtl, |d| d.border_l_1())
            .border_color(t.line);
        preview = match key {
            "snip" => preview.child(home::capture_scene(
                t,
                step as f32,
                self.i18n.text("coop.shell.pin"),
                self.i18n.tr("coop.toolbar.ocr", "OCR"),
            )),
            "file_search" => preview.child(home::search_scene(
                t,
                step as f32,
                self.i18n.code().starts_with("zh"),
            )),
            "color_picker" => {
                let colors = [
                    (
                        0xc96442,
                        ["#C96442", "201, 100, 66", "61% 0.14 38", "15° 56% 52%"],
                    ),
                    (
                        0x3b8559,
                        ["#3B8559", "59, 133, 89", "55% 0.10 155", "144° 39% 38%"],
                    ),
                    (
                        0x3f67c6,
                        ["#3F67C6", "63, 103, 198", "53% 0.16 264", "222° 54% 51%"],
                    ),
                ];
                let (color, values) = colors[step];
                let index = ["hex", "rgb", "oklch", "hsl"]
                    .iter()
                    .position(|f| *f == self.settings.color_picker_format)
                    .unwrap_or(0);
                preview
                    .child(
                        div()
                            .flex()
                            .items_center()
                            .gap(px(10.))
                            .font_family(cached_mono_font())
                            .child(
                                div()
                                    .size(px(24.))
                                    .rounded(px(t.radius_control))
                                    .bg(gpui_kit::rgb(color)),
                            )
                            .child(values[index]),
                    )
                    .child(self.format_segments("module-format", t, cx))
            }
            _ => {
                let action_text = if self.i18n.code() == "zh" {
                    tool.action_label_zh.to_owned()
                } else {
                    localized_action_label(tool, &self.i18n)
                };
                preview
                    .child(coop_icon(&resolve_tool_icon(key), 40.).text_color(t.text_2))
                    .child(
                        coop_button(
                            "preview-run",
                            action_text,
                            Some("act-chevron-right"),
                            ButtonKind::Ghost,
                            t,
                        )
                        .on_click(cx.listener(move |this, _, _, cx| {
                            this.launch_default(key, cx)
                        })),
                    )
            }
        };
        div()
            .flex()
            .when(rtl, |d| d.flex_row_reverse())
            .w_full()
            .mt(px(16.))
            .bg(t.surface)
            .rounded(px(t.radius_card))
            .overflow_hidden()
            .border_1()
            .border_color(t.line)
            .child(left)
            .child(preview.when(matches!(key, "snip" | "file_search" | "color_picker"), |d| {
                d.child(coop_button("preview-run", localized_action_label(tool, &self.i18n),
                    Some("act-chevron-right"), ButtonKind::Ghost, t)
                    .on_click(cx.listener(move |this, _, _, cx| this.launch_default(key, cx))))
            }))
    }

    pub(crate) fn render_module_page(
        &self,
        module: ModulePageId,
        t: &CoopThemeTokens,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let rtl = self.i18n.is_rtl();
        let mut tools = tools_for_module(module);
        // Start each page on the action shown on its home card.
        let first = match module {
            ModulePageId::Capture => "snip",
            ModulePageId::Input => "clipboard",
            ModulePageId::Search => "file_search",
            ModulePageId::Translate => "ocr",
            ModulePageId::Window => "snap_zones",
        };
        tools.sort_by_key(|tool| tool.key != first);
        let selected = tools[self.page_state.active_tool.min(tools.len() - 1)];
        let key = selected.key;
        let title = self.i18n.tr(module.title_i18n_key(), module.title_zh());
        let row = || {
            div()
                .flex()
                .when(rtl, |d| d.flex_row_reverse())
                .items_center()
                .gap(px(10.))
                .w_full()
        };
        let breadcrumb = row()
            .h(px(22.))
            .text_caption_regular()
            .text_color(t.text_2)
            .child(
                coop_button(
                    "back-home",
                    self.i18n.text("coop.shell.home"),
                    None,
                    ButtonKind::Ghost,
                    t,
                )
                .h(px(22.))
                .min_w(px(0.))
                .px(px(2.))
                .on_click(cx.listener(|this, _, window, cx| {
                    this.select_route(ShellRoute::Home, window, cx)
                })),
            )
            .child(if rtl { "‹" } else { "›" })
            .child(title.clone());
        let mut actual = self.settings.shortcut_for(key);
        if actual.is_empty() && self.is_tool_enabled(key) {
            actual = self.settings.intended_shortcut_for(key);
        }
        let hint = actual.join(" + ");
        let hotkeys = if hint.is_empty() {
            vec![]
        } else {
            vec![hint.as_str()]
        };
        let launch_label = if self.i18n.code() == "zh" {
            selected.action_label_zh.to_owned()
        } else {
            localized_action_label(selected, &self.i18n)
        };
        let launch_width = measure_shortcut_button_min_width_px(&launch_label, true, &hotkeys);
        let header = row()
            .mt(px(8.))
            .justify_between()
            .flex_wrap()
            .child(div().text_page_title().child(title))
            .child(
                coop_shortcut_button(
                    "module-launch",
                    launch_label,
                    Some(&resolve_tool_icon(key)),
                    &hotkeys,
                    ButtonKind::Primary,
                    t,
                )
                .min_w(px(launch_width))
                .on_click(cx.listener(move |this, _, _, cx| {
                    this.launch_default(key, cx)
                })),
            );
        let options = row()
            .justify_between()
            .flex_wrap()
            .mt(px(20.))
            .mb(px(8.))
            .child(div().flex_grow_1().text_section_title().child(format!(
                "{}{}{}",
                if self.i18n.code() == "zh" {
                    tab_label(selected).to_owned()
                } else {
                    localized_tool_name(selected, &self.i18n)
                },
                if self.i18n.code().starts_with("zh") { "" } else { " " },
                self.i18n.text("coop.shell.options")
            )))
            .when(module == ModulePageId::Capture, |d| {
                let label = match self.i18n.code() {
                    "zh" => "管理 / 导入截屏美化样式".to_owned(),
                    "zh-TW" => "管理 / 匯入擷圖美化樣式".to_owned(),
                    "en" => "Manage / import capture styles".to_owned(),
                    _ => format!(
                        "{} · {}",
                        self.i18n.text("capture.toolbarCustomizer.items.beauty"),
                        self.i18n.text("common.import"),
                    ),
                };
                d.child(
                    coop_button(
                        "capture-beauty-styles",
                        label,
                        Some("tool-beauty-shell"),
                        ButtonKind::Secondary,
                        t,
                    )
                    .on_click(cx.listener(|this, _, _, cx| {
                        this.summon_tool_by_key("snip", r#"{"op":"beauty"}"#, cx)
                    })),
                )
            })
            .child(
                coop_button(
                    "module-enable",
                    self.i18n.text("searchPage.enableAllCategories"),
                    Some("act-check"),
                    ButtonKind::Ghost,
                    t,
                )
                .min_w(px(0.))
                .when(!rtl, |d| d.pr(px(2.)))
                .when(rtl, |d| d.pl(px(2.)))
                .on_click(cx.listener(move |this, _, _, cx| {
                    this.set_module_tools_enabled(module, true, cx)
                })),
            );
        let mut list = coop_clipped_list_container(t).flex_shrink_0();
        // Bring the selected tool's switch and binding to the top. Preserve the
        // original tab indices so clicking a different row selects the right tab.
        let mut options_order: Vec<_> = tools.iter().enumerate().collect();
        options_order.sort_by_key(|(_, tool)| tool.key != key);
        for (position, (idx, tool)) in options_order.into_iter().enumerate() {
            let row_key = tool.key;
            let checked = self.is_tool_enabled(row_key);
            let mut trailing = div()
                .flex()
                .items_center()
                .gap(px(8.))
                .when(rtl, |d| d.flex_row_reverse());
            let shortcut = self.settings.shortcut_for(row_key);
            if !shortcut.is_empty() {
                trailing = trailing.child(coop_keycap(shortcut.join(" + "), t, false));
            }
            trailing = trailing.child(
                coop_switch(
                    SharedString::from(format!("mod-sw-{row_key}")),
                    checked,
                    false,
                    t,
                )
                .on_click(cx.listener(move |this, _, _, cx| {
                    cx.stop_propagation();
                    this.toggle_tool(row_key, cx);
                })),
            );
            let focus = t.tile;
            list = list
                .when(position > 0, |d| d.child(coop_inset_divider_rtl(t, rtl)))
                .child(
                    coop_list_row_rtl(
                        SharedString::from(format!("mod-row-{row_key}")),
                        &resolve_tool_icon(row_key),
                        tool.tone,
                        localized_tool_name(tool, &self.i18n),
                        tool.description(&self.i18n),
                        trailing.into_any_element(),
                        t,
                        rtl,
                    )
                    .cursor_pointer()
                    .tab_index(0)
                    .focus_visible(move |d| d.bg(focus))
                    .on_click(cx.listener(move |this, _, _, cx| {
                        this.page_state.active_tool = idx;
                        this.page_state.preview_step = 0;
                        this.edit_hotkey = None;
                        cx.notify();
                    })),
                );
        }
        div()
            .id(SharedString::from(format!("module-page-{}", module.id())))
            .min_w_0()
            .min_h_0()
            .size_full()
            .overflow_y_scroll()
            .child(
                div()
                    .flex()
                    .flex_col()
                    .w_full()
                    .flex_shrink_0()
                    .text_color(t.text)
                    .child(breadcrumb)
                    .child(header)
                    .child(
                        self.module_segments(module, &tools, t, window, cx)
                            .mt(px(22.)),
                    )
                    .child(self.tool_workbench(selected, t, cx))
                    .when(selected.key == "keycast", |d| d.child(self.keycast_controls(t, cx)))
                    .child(options)
                    .child(list)
                    .pb(px(24.)),
            )
    }
}
