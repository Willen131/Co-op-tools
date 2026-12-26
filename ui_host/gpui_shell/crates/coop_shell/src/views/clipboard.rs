// Purpose: Alt+V virtual-scroll clipboard drawer and embedded text expander GPUI view.
// Entry: ClipboardDrawerView, open_clipboard(), AuxiliarySurfaceView impl for ClipboardDrawer.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/clipboard.rs (N-05 WRITE_LOCK).
// Ownership: Owns transient UI state and async IPC tasks; persistent history stays in host SQLite.
// Thread: UI-Thread GPUI render/events; Kernel.v1 and Clipboard.v1 reply pipes run off UI thread.
// Failure: Reports honest IPC/pipe errors; never fakes history, never logs body, never steals focus.

#[path = "clipboard_client.rs"]
pub mod client;
#[path = "clipboard_fields.rs"]
pub(crate) mod fields;
#[path = "clipboard_glass.rs"]
mod glass;
#[path = "clipboard_i18n.rs"]
mod i18n_local;
#[path = "clipboard_media.rs"]
mod media;
#[path = "clipboard_panels.rs"]
mod panels;
#[path = "clipboard_preview.rs"]
mod preview;
#[path = "clipboard_render.rs"]
mod render;
#[path = "clipboard_requests.rs"]
pub(crate) mod requests;

use std::cell::RefCell;
use std::sync::Arc;
use std::time::Duration;

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, px, AnyElement, App, AppContext as _, Context, FocusHandle, Focusable, Hsla, InteractiveElement, IntoElement,
    KeyDownEvent, MouseButton, MouseDownEvent, MouseMoveEvent, MouseUpEvent, ParentElement, Pixels, Point, Render, Rgba,
    ScrollStrategy, SharedString, StatefulInteractiveElement as _, Styled as _, UniformListScrollHandle, Window,
};

use crate::assets::coop_icon;
use crate::kernel_ipc::{KernelCommand, KernelIpcOutcome, KernelStatus};
use crate::primitives::{coop_button, coop_keycap_row, coop_switch, coop_virtual_list_shell, ButtonKind};
use crate::theme::{apply_gpui_theme, CoopThemeTokens, IconTileTone};
use crate::typography::{tabular_num_features, CoopTypographyExt};
use crate::views::{AuxiliarySurfaceKind, AuxiliarySurfaceView, SharedShellContext};
use crate::win32_host::build_auxiliary_window_options;

use client::{
    apply_acrylic_to_own_window, build_detail_payload, build_filtered_page_payload, build_group_payload,
    build_item_op_payload, build_pin_payload, build_preview_payload, build_queue_payload, build_remove_rule_payload,
    build_rename_payload, build_rules_payload, build_save_rule_payload, expected_host_pid, is_main_window_visible,
    next_request_hex32, read_clipboard_reply_pipe, ClipboardDetailResponse, ClipboardEntry, ClipboardPageResponse,
    TextExpanderPreviewResponse, TextExpanderRule, TextExpanderRulesResponse, CLIPBOARD_TOOL_ID,
    TEXT_EXPANDER_TOOL_ID,
};
use i18n_local::{
    feedback_for_label, format_file_count_badge, format_files_summary, format_queue_bar, format_relative_age_i18n,
    format_status as format_clip_status, kind_label, text as clip_text, ClipText, ClipboardStatus,
};

pub const CLIPBOARD_WINDOW_TITLE: &str = "Co-op Tools · 剪贴板时间轴";
const DRAWER_W: f32 = 568.0;
const DRAWER_H: f32 = 648.0;
const DRAG_THRESHOLD_PX: f32 = 10.0;

#[derive(Clone, Copy)]
struct AcrylicPalette {
    bar: Hsla,
    border: Hsla,
    divider: Hsla,
    hover: Hsla,
    selected: Hsla,
}

fn rgba_u8(r: u8, g: u8, b: u8, a: f32) -> Hsla {
    Rgba {
        r: (r as f32) / 255.0,
        g: (g as f32) / 255.0,
        b: (b as f32) / 255.0,
        a,
    }
    .into()
}

fn acrylic_palette(dark: bool) -> AcrylicPalette {
    if dark {
        AcrylicPalette {
            bar: rgba_u8(28, 28, 30, 0.70),
            border: rgba_u8(255, 255, 255, 0.11),
            divider: rgba_u8(255, 255, 255, 0.08),
            hover: rgba_u8(255, 255, 255, 0.08),
            selected: rgba_u8(255, 255, 255, 0.10),
        }
    } else {
        AcrylicPalette {
            bar: rgba_u8(246, 245, 242, 0.70),
            border: rgba_u8(0, 0, 0, 0.09),
            divider: rgba_u8(0, 0, 0, 0.07),
            hover: rgba_u8(0, 0, 0, 0.04),
            selected: rgba_u8(0, 0, 0, 0.06),
        }
    }
}

struct PendingClipboardOpen {
    ctx: Option<(SharedShellContext, DrawerTab)>,
}

thread_local! {
    static OPENING_CLIPBOARD: RefCell<Option<PendingClipboardOpen>> = const { RefCell::new(None) };
}

struct OpeningReset;
impl OpeningReset {
    fn begin(ctx: &SharedShellContext, tab: DrawerTab) -> Option<Self> {
        OPENING_CLIPBOARD.with(|slot| {
            let mut slot = slot.borrow_mut();
            if let Some(pending) = slot.as_mut() {
                if !ctx.prewarming {
                    pending.ctx = Some((ctx.clone(), tab));
                }
                return None;
            }
            *slot = Some(PendingClipboardOpen { ctx: None });
            Some(Self)
        })
    }

    fn take_pending_real(&self) -> Option<(SharedShellContext, DrawerTab)> {
        OPENING_CLIPBOARD.with(|slot| slot.borrow_mut().as_mut()?.ctx.take())
    }
}

impl Drop for OpeningReset {
    fn drop(&mut self) {
        OPENING_CLIPBOARD.with(|slot| {
            slot.borrow_mut().take();
        });
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum DrawerTab {
    History,
    Phrases,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum KindFilter {
    All,
    Text,
    Image,
    Files,
    Pinned,
}

impl KindFilter {
    fn wire(self) -> &'static str {
        match self {
            Self::All => "all",
            Self::Text => "text",
            Self::Image => "image",
            Self::Files => "files",
            Self::Pinned => "pinned",
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum InlineInputMode {
    Search,
    Rename(i64),
    Group(i64),
    RuleTrigger,
    RuleLabel,
    RuleReplacement,
}

use crate::views::clipboard::fields::{Edit, Field};
pub struct ClipboardDrawerView {
    query_edit: Field,
    inline_edit: Field,
    trigger_edit: Field,
    label_edit: Field,
    replacement_edit: Field,
    window_id: gpui_kit::WindowId,
    ctx: SharedShellContext,
    backdrop_accepted: bool,
    drawer_pinned: bool,
    tab: DrawerTab,
    kind_filter: KindFilter,
    query: String,
    input_mode: InlineInputMode,
    inline_buffer: String,
    entries: Vec<ClipboardEntry>,
    next_cursor: i64,
    queue: Vec<i64>,
    selected_idx: usize,
    monitoring_enabled: bool,
    expander_enabled: bool,
    rules: Vec<TextExpanderRule>,
    macros: Vec<String>,
    draft_rule: TextExpanderRule,
    confirm_remove_rule_id: Option<String>,
    preview_text: String,
    preview_left: i64,
    drag_origin: Option<(i64, Point<Pixels>)>,
    drag_dispatched: bool,
    hovered_id: Option<i64>,
    hovered_action: Option<(i64, panels::RowActionKind)>,
    preview_expanded: bool,
    preview_detail_rev: u64,
    preview_detail_id: Option<i64>,
    preview_loading: bool,
    media_cache: media::LruImageCache,
    thumb_sched: media::DetailThumbScheduler,
    scroll_handle: UniformListScrollHandle,
    rules_scroll: UniformListScrollHandle,
    focus_handle: FocusHandle,
    requests: requests::Requests,
    loading: bool,
    status: ClipboardStatus,
    feedback_text: Option<String>,
}

fn try_reuse_clipboard(ctx: &SharedShellContext, tab: DrawerTab, cx: &mut App) -> bool {
    let Some(handle) = AuxiliarySurfaceKind::ClipboardDrawer.window(cx) else {
        return false;
    };
    let prewarming = ctx.prewarming;
    handle
        .update(cx, |root, window, cx| {
            let Ok(root) = root.downcast::<gpui_kit::base::Root>() else {
                return false;
            };
            let Ok(view) = root.read(cx).view().clone().downcast::<ClipboardDrawerView>() else {
                return false;
            };
            view.update(cx, |this, cx| {
                if !prewarming {
                    this.select_tab(tab);
                    this.activate_tab(window, cx);
                }
                this.apply_context(ctx, cx);
            });
            true
        })
        .unwrap_or(false)
}

pub fn open_clipboard(ctx: SharedShellContext, cx: &mut App) {
    open_tab(ctx, DrawerTab::History, cx);
}
pub fn open_phrases(ctx: SharedShellContext, cx: &mut App) {
    open_tab(ctx, DrawerTab::Phrases, cx);
}
fn open_tab(ctx: SharedShellContext, tab: DrawerTab, cx: &mut App) {
    // Coalesce opens even after GPUI registers the handle but before task completion.
    let Some(guard) = OpeningReset::begin(&ctx, tab) else {
        return;
    };
    let prewarming = ctx.prewarming;
    if try_reuse_clipboard(&ctx, tab, cx) {
        return;
    }
    let tokens = ctx.tokens();
    apply_gpui_theme(&tokens, cx);
    let mut opts = build_auxiliary_window_options(CLIPBOARD_WINDOW_TITLE, DRAWER_W, DRAWER_H, false, cx);
    glass::configure_window(&mut opts);
    crate::views::prepare_window(&ctx, &mut opts);
    crate::focus_dismiss::begin_surface_opening(AuxiliarySurfaceKind::ClipboardDrawer, cx);

    let task = gpui_kit::open_window(opts, cx, move |window, cx| {
        crate::views::install_close_handler(window, cx);
        cx.new(|cx| ClipboardDrawerView::new(ctx, tab, window, cx))
    });
    cx.spawn(async move |cx| {
        let reset = guard;
        match task.await {
            Ok((handle, view)) => {
                let _ = cx.update(|cx| {
                    crate::focus_dismiss::end_surface_opening(AuxiliarySurfaceKind::ClipboardDrawer, cx);
                });
                let pending_real = reset.take_pending_real();
                if !glass::should_reveal(prewarming, pending_real.is_some()) {
                    return;
                }
                let _ = cx.update(|cx| {
                    handle.update(cx, |_, window, cx| {
                        // A cold constructor already requested its first page.
                        if let Some((real_ctx, requested)) = pending_real {
                            view.update(cx, |this, cx| {
                                let reload = prewarming || this.tab != requested;
                                this.select_tab(requested);
                                this.activate_tab(window, cx);
                                this.sync_context(&real_ctx, reload, cx);
                            });
                        } else {
                            view.update(cx, |this, cx| this.activate_tab(window, cx));
                        }
                    })
                });
            }
            Err(err) => {
                crate::trace(&format!("clipboard open_window failed: {err:?}"));
                eprintln!("clipboard open_window failed: {err:?}");
                let _ = cx.update(|cx| {
                    crate::focus_dismiss::end_surface_opening(AuxiliarySurfaceKind::ClipboardDrawer, cx);
                    if !is_main_window_visible() && cx.windows().len() <= 1 {
                        cx.quit();
                    }
                });
            }
        }
    })
    .detach();
}

impl ClipboardDrawerView {
    fn new(ctx: SharedShellContext, tab: DrawerTab, window: &mut Window, cx: &mut Context<Self>) -> Self {
        let tokens = ctx.tokens();
        let backdrop_accepted = apply_acrylic_to_own_window(CLIPBOARD_WINDOW_TITLE, tokens.dark);
        let prewarming = ctx.prewarming;
        let monitoring_enabled = ctx.settings.enabled_tools.get("clipboard").copied().unwrap_or(true);
        let expander_enabled = ctx.settings.enabled_tools.get("text_expander").copied().unwrap_or(true);
        let focus_handle = cx.focus_handle();
        let window_id = window.window_handle().window_id();
        let weak = cx.entity().downgrade();
        crate::focus_dismiss::register_dismiss_hook(
            window.window_handle().window_id(),
            move |cx| {
                let _ = weak.update(cx, |this, cx| {
                    this.clear_transient_and_notify_host_dismiss(cx);
                });
            },
            cx,
        );

        let mut view = Self {
            replacement_edit: Field::new(
                ctx.i18n.tr("textExpander.fieldReplacement", "Replacement"),
                3,
                window,
                cx,
                |this, event, _window, _cx| match event {
                    Edit::Focus => {
                        this.input_mode = InlineInputMode::RuleReplacement;
                    }
                    Edit::Changed(value) => {
                        this.draft_rule.replacement = value;
                        this.invalidate_preview();
                    }
                    Edit::Submit => {}
                },
            ),
            label_edit: Field::new(
                ctx.i18n.tr("textExpander.fieldLabel", "Label"),
                1,
                window,
                cx,
                |this, event, _window, _cx| match event {
                    Edit::Focus => {
                        this.input_mode = InlineInputMode::RuleLabel;
                    }
                    Edit::Changed(value) => {
                        this.draft_rule.label = value;
                    }
                    Edit::Submit => this.fetch_preview(_cx),
                },
            ),
            trigger_edit: Field::new(
                ctx.i18n.tr("textExpander.fieldTrigger", "Trigger"),
                1,
                window,
                cx,
                |this, event, _window, _cx| match event {
                    Edit::Focus => {
                        this.input_mode = InlineInputMode::RuleTrigger;
                    }
                    Edit::Changed(value) => {
                        this.draft_rule.trigger = value;
                    }
                    Edit::Submit => this.fetch_preview(_cx),
                },
            ),
            inline_edit: Field::new("", 1, window, cx, |this, event, _window, _cx| match event {
                Edit::Focus => {}
                Edit::Changed(value) => {
                    this.inline_buffer = value;
                }
                Edit::Submit => this.commit_inline_input(_cx),
            }),
            query_edit: Field::new(
                ctx.i18n.tr("clipboard.searchPlaceholder", "Search…"),
                1,
                window,
                cx,
                |this, event, _window, _cx| match event {
                    Edit::Focus => {
                        // A focus notification can arrive after WM_CLOSE. Only an
                        // explicit open or a pointer/key action may reveal the HWND.
                        this.input_mode = InlineInputMode::Search;
                    }
                    Edit::Changed(value) => {
                        if !requests::replace_query(&mut this.query, value) {
                            this.set_status(ClipboardStatus::QueryTooLong);
                        } else {
                            this.debounce_search(_cx);
                        }
                    }
                    Edit::Submit => this.paste_selected(_cx),
                },
            ),
            window_id,
            ctx,
            backdrop_accepted,
            drawer_pinned: false,
            tab,
            kind_filter: KindFilter::All,
            query: String::new(),
            input_mode: InlineInputMode::Search,
            inline_buffer: String::new(),
            entries: Vec::new(),
            next_cursor: 0,
            queue: Vec::new(),
            selected_idx: 0,
            monitoring_enabled,
            expander_enabled,
            rules: Vec::new(),
            macros: Vec::new(),
            draft_rule: TextExpanderRule {
                id: "rule_new".into(),
                label: String::new(),
                trigger: String::new(),
                replacement: String::new(),
                enabled: true,
                mode: 1,
                case_sensitive: false,
                fullwidth_sensitive: false,
                keep_delimiter: true,
            },
            confirm_remove_rule_id: None,
            preview_text: String::new(),
            preview_left: 0,
            drag_origin: None,
            drag_dispatched: false,
            hovered_id: None,
            hovered_action: None,
            preview_expanded: true,
            preview_detail_rev: 0,
            preview_detail_id: None,
            preview_loading: false,
            media_cache: media::LruImageCache::default(),
            thumb_sched: media::DetailThumbScheduler::default(),
            scroll_handle: UniformListScrollHandle::new(),
            rules_scroll: UniformListScrollHandle::new(),
            focus_handle,
            requests: requests::Requests::default(),
            loading: false,
            status: if prewarming {
                ClipboardStatus::Idle
            } else {
                ClipboardStatus::Connecting
            },
            feedback_text: None,
        };
        // Never resubmit Summon(20, "show") and NEVER read clipboard/history during prewarming.
        if !prewarming {
            view.select_tab(tab);
            match tab {
                DrawerTab::History => view.fetch_page(0, false, cx),
                DrawerTab::Phrases => view.fetch_rules(cx),
            }
        }
        view
    }

    fn activate_tab(&self, window: &mut Window, cx: &mut Context<Self>) {
        client::activate_editor(CLIPBOARD_WINDOW_TITLE, window, cx);
        match self.tab {
            DrawerTab::History => self.query_edit.focus(window, cx),
            DrawerTab::Phrases => self.trigger_edit.focus(window, cx),
        }
    }

    fn select_tab(&mut self, tab: DrawerTab) {
        self.tab = tab;
        self.inline_buffer.clear();
        self.hovered_id = None;
        self.hovered_action = None;
        self.input_mode = if tab == DrawerTab::History {
            InlineInputMode::Search
        } else {
            InlineInputMode::RuleTrigger
        };
    }
    fn paste_selected(&mut self, cx: &mut Context<Self>) {
        if self.tab != DrawerTab::History || self.input_mode != InlineInputMode::Search {
            return;
        }
        if let Some(entry) = self.entries.get(self.selected_idx) {
            let payload = build_item_op_payload("paste", entry.id);
            self.dispatch_cmd(
                "Paste",
                KernelCommand::Summon {
                    tool_id: CLIPBOARD_TOOL_ID,
                    payload,
                },
                false,
                cx,
            );
        }
    }
    fn reset_draft_rule(&mut self) {
        self.draft_rule = TextExpanderRule {
            id: "rule_new".into(),
            label: String::new(),
            trigger: String::new(),
            replacement: String::new(),
            enabled: true,
            mode: 1,
            case_sensitive: false,
            fullwidth_sensitive: false,
            keep_delimiter: true,
        };
        self.confirm_remove_rule_id = None;
        self.invalidate_preview();
        self.input_mode = InlineInputMode::RuleTrigger;
    }

    fn clear_transient_and_notify_host_dismiss(&mut self, cx: &mut Context<Self>) {
        self.input_mode = InlineInputMode::Search;
        self.inline_buffer.clear();
        self.drag_origin = None;
        self.drag_dispatched = false;
        self.hovered_id = None;
        self.hovered_action = None;
        self.preview_loading = false;
        self.preview_detail_rev = self.preview_detail_rev.wrapping_add(1);
        self.confirm_remove_rule_id = None;
        self.requests.cancel_pending_on_hide();
        self.thumb_sched.cancel_pending_on_hide();
        self.media_cache.shrink_on_hide(media::HIDE_KEEP_HOT_THUMBS, cx);
        self.loading = false;
        let _ = self.ctx.ipc.submit(KernelCommand::Dismiss {
            tool_id: CLIPBOARD_TOOL_ID,
        });
    }

    pub fn trim_media_cache(&mut self, cx: &mut Context<Self>) {
        self.thumb_sched.cancel_pending_on_hide();
        self.preview_detail_rev = self.preview_detail_rev.wrapping_add(1);
        self.preview_detail_id = None;
        self.preview_loading = false;
        self.media_cache.clear_all(cx);
    }

    fn dismiss_and_close(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        self.clear_transient_and_notify_host_dismiss(cx);
        crate::views::dismiss(window, cx);
    }

    fn toggle_in_queue(&mut self, id: i64, cx: &mut Context<Self>) {
        let mut next_q = self.queue.clone();
        if let Some(pos) = next_q.iter().position(|&x| x == id) {
            next_q.remove(pos);
        } else {
            next_q.push(id);
        }
        let payload = build_queue_payload(&next_q);
        self.dispatch_cmd(
            "PasteQueue",
            KernelCommand::Summon {
                tool_id: CLIPBOARD_TOOL_ID,
                payload,
            },
            true,
            cx,
        );
    }

    fn handle_mouse_move(&mut self, ev: &MouseMoveEvent, cx: &mut Context<Self>) {
        if self.drag_dispatched {
            return;
        }
        if let Some((id, start)) = self.drag_origin {
            let dx = f32::from(ev.position.x - start.x);
            let dy = f32::from(ev.position.y - start.y);
            if dx * dx + dy * dy >= DRAG_THRESHOLD_PX * DRAG_THRESHOLD_PX {
                self.drag_dispatched = true;
                self.drag_origin = None;
                self.hovered_action = None;
                let payload = build_item_op_payload("drag", id);
                self.dispatch_cmd(
                    "DragPaste",
                    KernelCommand::Summon {
                        tool_id: CLIPBOARD_TOOL_ID,
                        payload,
                    },
                    false,
                    cx,
                );
            }
        }
    }

    fn handle_mouse_up(&mut self, _ev: &MouseUpEvent, _cx: &mut Context<Self>) {
        self.drag_origin = None;
        self.drag_dispatched = false;
    }

    fn commit_inline_input(&mut self, cx: &mut Context<Self>) {
        match self.input_mode {
            InlineInputMode::Rename(id) => {
                let payload = build_rename_payload(id, self.inline_buffer.trim());
                self.input_mode = InlineInputMode::Search;
                self.inline_buffer.clear();
                self.dispatch_cmd(
                    "Rename",
                    KernelCommand::Summon {
                        tool_id: CLIPBOARD_TOOL_ID,
                        payload,
                    },
                    true,
                    cx,
                );
            }
            InlineInputMode::Group(id) => {
                let payload = build_group_payload(id, self.inline_buffer.trim());
                self.input_mode = InlineInputMode::Search;
                self.inline_buffer.clear();
                self.dispatch_cmd(
                    "Group",
                    KernelCommand::Summon {
                        tool_id: CLIPBOARD_TOOL_ID,
                        payload,
                    },
                    true,
                    cx,
                );
            }
            InlineInputMode::Search => {
                self.fetch_page(0, false, cx);
            }
            InlineInputMode::RuleTrigger | InlineInputMode::RuleLabel | InlineInputMode::RuleReplacement => {
                self.fetch_preview(cx);
            }
        }
    }

    fn capture_history(&mut self, ev: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        if self.tab != DrawerTab::History || self.input_mode != InlineInputMode::Search
            || self.query_edit.composing(cx) || ev.keystroke.modifiers != Default::default() {
            return;
        }
        match ev.keystroke.key.as_str() {
            "up" | "down" => self.handle_key_down(ev, window, cx),
            "enter" if !ev.is_held => self.paste_selected(cx),
            "enter" => {},
            _ => return,
        }
        cx.stop_propagation();
    }

    fn handle_key_down(&mut self, ev: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        if self.query_edit.composing(cx)
            || self.inline_edit.composing(cx)
            || self.trigger_edit.composing(cx)
            || self.label_edit.composing(cx)
            || self.replacement_edit.composing(cx)
        {
            return;
        }
        let key = ev.keystroke.key.as_str();
        match key {
            "escape" => {
                if self.confirm_remove_rule_id.take().is_some() {
                    cx.notify();
                } else if self.input_mode != InlineInputMode::Search {
                    self.input_mode = InlineInputMode::Search;
                    self.inline_buffer.clear();
                    cx.notify();
                } else if self.tab == DrawerTab::History && !self.query.is_empty() {
                    self.query.clear();
                    self.change_search(Duration::ZERO, cx);
                } else {
                    self.dismiss_and_close(window, cx);
                }
            }
            "tab" => {
                if self.tab == DrawerTab::Phrases {
                    self.input_mode = match self.input_mode {
                        InlineInputMode::RuleTrigger => InlineInputMode::RuleLabel,
                        InlineInputMode::RuleLabel => InlineInputMode::RuleReplacement,
                        _ => InlineInputMode::RuleTrigger,
                    };
                } else {
                    self.tab = DrawerTab::Phrases;
                    self.input_mode = InlineInputMode::RuleTrigger;
                    self.fetch_rules(cx);
                }
                client::activate_editor(CLIPBOARD_WINDOW_TITLE, window, cx);
                match self.input_mode {
                    InlineInputMode::RuleLabel => self.label_edit.focus(window, cx),
                    InlineInputMode::RuleReplacement => self.replacement_edit.focus(window, cx),
                    _ => self.trigger_edit.focus(window, cx),
                }
                cx.notify();
            }
            "home" if self.tab == DrawerTab::History && !self.entries.is_empty() => {
                self.selected_idx = 0;
                self.scroll_handle.scroll_to_item(0, ScrollStrategy::Nearest);
                self.schedule_selected_detail(cx);
                cx.notify();
            }
            "end" if self.tab == DrawerTab::History && !self.entries.is_empty() => {
                self.selected_idx = self.entries.len() - 1;
                self.scroll_handle
                    .scroll_to_item(self.selected_idx, ScrollStrategy::Nearest);
                self.schedule_selected_detail(cx);
                cx.notify();
            }
            "pageup" if self.tab == DrawerTab::History && !self.entries.is_empty() => {
                self.selected_idx = self.selected_idx.saturating_sub(6);
                self.scroll_handle
                    .scroll_to_item(self.selected_idx, ScrollStrategy::Nearest);
                self.schedule_selected_detail(cx);
                cx.notify();
            }
            "pagedown" if self.tab == DrawerTab::History && !self.entries.is_empty() => {
                self.selected_idx = (self.selected_idx + 6).min(self.entries.len() - 1);
                self.scroll_handle
                    .scroll_to_item(self.selected_idx, ScrollStrategy::Nearest);
                self.schedule_selected_detail(cx);
                cx.notify();
            }
            "up" if self.tab == DrawerTab::History => {
                let len = self.entries.len();
                if len > 0 {
                    self.selected_idx = self.selected_idx.saturating_sub(1);
                    self.scroll_handle
                        .scroll_to_item(self.selected_idx, ScrollStrategy::Nearest);
                    self.schedule_selected_detail(cx);
                    cx.notify();
                }
            }
            "down" if self.tab == DrawerTab::History => {
                let len = self.entries.len();
                if len > 0 {
                    self.selected_idx = (self.selected_idx + 1).min(len - 1);
                    self.scroll_handle
                        .scroll_to_item(self.selected_idx, ScrollStrategy::Nearest);
                    self.schedule_selected_detail(cx);
                    cx.notify();
                }
            }
            _ => {}
        }
    }
}

impl AuxiliarySurfaceView for ClipboardDrawerView {
    fn surface_kind() -> AuxiliarySurfaceKind {
        AuxiliarySurfaceKind::ClipboardDrawer
    }

    fn apply_context(&mut self, ctx: &SharedShellContext, cx: &mut Context<Self>) {
        self.sync_context(ctx, !ctx.prewarming, cx);
    }
}

impl ClipboardDrawerView {
    fn sync_context(&mut self, ctx: &SharedShellContext, reload: bool, cx: &mut Context<Self>) {
        let theme_changed = self.ctx.variant != ctx.variant
            || self.ctx.color_mode != ctx.color_mode
            || self.ctx.system_dark != ctx.system_dark;
        self.ctx = ctx.clone();
        if self.requests.monitor_toggle_rev == 0 {
            if let Some(&val) = ctx.settings.enabled_tools.get("clipboard") {
                self.monitoring_enabled = val;
            }
        }
        if self.requests.expander_toggle_rev == 0 {
            if let Some(&val) = ctx.settings.enabled_tools.get("text_expander") {
                self.expander_enabled = val;
            }
        }
        if theme_changed || !self.backdrop_accepted {
            let tokens = self.ctx.tokens();
            apply_gpui_theme(&tokens, cx);
            self.backdrop_accepted = apply_acrylic_to_own_window(CLIPBOARD_WINDOW_TITLE, tokens.dark);
        }
        if reload {
            match self.tab {
                DrawerTab::History => self.reopen_history(cx),
                DrawerTab::Phrases => self.fetch_rules(cx),
            }
        } else {
            cx.notify();
        }
    }
}

impl Focusable for ClipboardDrawerView {
    fn focus_handle(&self, _cx: &App) -> FocusHandle {
        self.focus_handle.clone()
    }
}
