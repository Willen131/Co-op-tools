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
#[path = "clipboard_pointer.rs"]
mod pointer;
use pointer::RowPointer;
#[path = "clipboard_preview.rs"]
mod preview;
#[path = "clipboard_render.rs"]
mod render;
#[path = "clipboard_requests.rs"]
pub(crate) mod requests;
#[path = "clipboard_time_clear.rs"]
mod time_clear;

use std::cell::RefCell;
use std::collections::BTreeSet;
use std::sync::Arc;
use std::time::Duration;

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, px, AnyElement, App, AppContext as _, Context, FocusHandle, Focusable, Hsla, InteractiveElement, IntoElement,
    KeyDownEvent, Modifiers, MouseButton, MouseDownEvent, MouseMoveEvent, MouseUpEvent, ParentElement, Pixels, Point,
    Render, Rgba, ScrollStrategy, SharedString, StatefulInteractiveElement as _, Styled as _, UniformListScrollHandle,
    Window,
};

use crate::assets::coop_icon;
use crate::kernel_ipc::{KernelCommand, KernelIpcOutcome, KernelStatus};
use crate::primitives::{coop_button, coop_keycap_row, coop_switch, coop_virtual_list_shell, ButtonKind};
use crate::theme::{apply_gpui_theme, CoopThemeTokens, IconTileTone};
use crate::typography::{tabular_num_features, CoopTypographyExt};
use crate::views::{AuxiliarySurfaceKind, AuxiliarySurfaceView, SharedShellContext};
use crate::win32_host::build_auxiliary_window_options;

use client::{
    apply_acrylic_to_own_window, build_clear_payload, build_delete_payload, build_detail_payload,
    build_filtered_page_payload, build_group_payload, build_item_op_payload, build_pin_payload, build_preview_payload,
    build_queue_payload, build_remove_rule_payload, build_rename_payload, build_rules_payload, build_save_rule_payload,
    expected_host_pid, is_main_window_visible, next_request_hex32, read_clipboard_reply_pipe, sanitize_delete_ids,
    ClipboardDetailResponse, ClipboardEntry, ClipboardPageResponse, TextExpanderPreviewResponse, TextExpanderRule,
    TextExpanderRulesResponse, CLIPBOARD_TOOL_ID, TEXT_EXPANDER_TOOL_ID,
};
use i18n_local::{
    feedback_for_label, format_file_count_badge, format_files_summary, format_queue_bar,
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
    selected_ids: BTreeSet<i64>,
    // The toolbar mode stays active even after the last checkbox is cleared.
    explicit_multi_select: bool,
    selection_anchor: usize,
    clear_panel: time_clear::ClearPanelState,
    monitoring_enabled: bool,
    expander_enabled: bool,
    rules: Vec<TextExpanderRule>,
    macros: Vec<String>,
    draft_rule: TextExpanderRule,
    confirm_remove_rule_id: Option<String>,
    preview_text: String,
    preview_left: i64,
    pointer: RowPointer,
    last_row_motion: Point<Pixels>,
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
                &ctx.i18n,
                |i18n| i18n.tr("textExpander.fieldReplacement", "Replacement").into(),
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
                &ctx.i18n,
                |i18n| i18n.tr("textExpander.fieldLabel", "Label").into(),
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
                &ctx.i18n,
                |i18n| i18n.tr("textExpander.fieldTrigger", "Trigger").into(),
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
            inline_edit: Field::new(
                &ctx.i18n,
                |_| SharedString::default(),
                1,
                window,
                cx,
                |this, event, _window, _cx| match event {
                    Edit::Focus => {}
                    Edit::Changed(value) => {
                        this.inline_buffer = value;
                    }
                    Edit::Submit => this.commit_inline_input(_window, _cx),
                },
            ),
            query_edit: Field::new(
                &ctx.i18n,
                |i18n| i18n.tr("clipboard.searchPlaceholder", "Search…").into(),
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
            selected_ids: BTreeSet::new(),
            explicit_multi_select: false,
            selection_anchor: 0,
            clear_panel: time_clear::ClearPanelState::default(),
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
            pointer: RowPointer::Idle,
            last_row_motion: window.mouse_position(),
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

    fn clear_compositions(&self, window: &mut Window, cx: &mut App) {
        self.query_edit.clear_composition(&self.query, window, cx);
        self.inline_edit.clear_composition(&self.inline_buffer, window, cx);
        self.trigger_edit.clear_composition(&self.draft_rule.trigger, window, cx);
        self.label_edit.clear_composition(&self.draft_rule.label, window, cx);
        self.replacement_edit.clear_composition(&self.draft_rule.replacement, window, cx);
    }

    fn activate_tab(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        client::activate_editor(CLIPBOARD_WINDOW_TITLE, window, cx);
        self.clear_compositions(window, cx);
        self.reset_pointer();
        self.last_row_motion = client::cursor_on_reveal(window, cx);
        match self.tab {
            DrawerTab::History => self.query_edit.focus(window, cx),
            DrawerTab::Phrases => self.trigger_edit.focus(window, cx),
        }
    }

    fn select_tab(&mut self, tab: DrawerTab) {
        self.tab = tab;
        self.inline_buffer.clear();
        self.reset_history_interaction();
        self.clear_panel.open = false;
        self.input_mode = if tab == DrawerTab::History {
            InlineInputMode::Search
        } else {
            InlineInputMode::RuleTrigger
        };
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
        self.reset_history_interaction();
        self.clear_panel.open = false;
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
        self.clear_compositions(window, cx);
        self.clear_transient_and_notify_host_dismiss(cx);
        crate::views::dismiss(window, cx);
    }

    fn history_ready(&self) -> bool {
        self.tab == DrawerTab::History && self.input_mode == InlineInputMode::Search && !self.clear_panel.open
    }

    fn reset_pointer(&mut self) {
        self.pointer = RowPointer::Idle;
    }

    fn reset_history_interaction(&mut self) {
        self.reset_pointer();
        self.selected_idx = 0;
        self.selection_anchor = 0;
        self.selected_ids.clear();
        self.explicit_multi_select = false;
    }

    fn in_multi_select(&self) -> bool {
        multi_select_active(self.explicit_multi_select, &self.selected_ids)
    }

    fn enter_multi_select(&mut self, cx: &mut Context<Self>) {
        if !self.history_ready() {
            return;
        }
        self.reset_pointer();
        self.explicit_multi_select = true;
        self.selection_anchor = self.selected_idx;
        cx.notify();
    }

    fn can_act_on_row(&self, id: i64) -> bool {
        self.history_ready() && !self.in_multi_select() && self.pointer.hovered(id)
    }

    fn handle_mouse_move(&mut self, ev: &MouseMoveEvent, cx: &mut Context<Self>) {
        // A mouse-up outside the drawer may never reach its mouse-up listener.
        if ev.pressed_button != Some(MouseButton::Left) || self.in_multi_select() || !self.history_ready() {
            self.pointer.release_drag();
            return;
        }
        let RowPointer::Pressed(id, start) = self.pointer else { return };
        let dx = f32::from(ev.position.x - start.x);
        let dy = f32::from(ev.position.y - start.y);
        if dx * dx + dy * dy < DRAG_THRESHOLD_PX * DRAG_THRESHOLD_PX {
            return;
        }
        self.reset_pointer();
        if let Some(cmd) = requests::transfer_command("drag", id, self.in_multi_select()) {
            self.pointer = RowPointer::Dragging;
            self.dispatch_cmd("DragPaste", cmd, false, cx);
        }
    }

    fn handle_mouse_up(&mut self, _ev: &MouseUpEvent, _cx: &mut Context<Self>) {
        self.pointer.release_drag();
    }

    fn commit_inline_input(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        match self.input_mode {
            InlineInputMode::Rename(id) => {
                let payload = build_rename_payload(id, self.inline_buffer.trim());
                self.input_mode = InlineInputMode::Search;
                self.inline_buffer.clear();
                self.inline_edit.clear_composition("", window, cx);
                self.query_edit.focus(window, cx);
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
                self.inline_edit.clear_composition("", window, cx);
                self.query_edit.focus(window, cx);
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

    pub(super) fn close_clear_panel(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if self.clear_panel.open {
            self.clear_panel.open = false;
            self.query_edit.focus(window, cx);
            cx.notify();
        }
    }

    pub(super) fn confirm_clear_history(&mut self, window: &mut Window, cx: &mut Context<Self>) {
        if !self.clear_panel.open { return; }
        let payload = build_clear_payload(
            self.clear_panel.scope.as_ipc_str(),
            self.clear_panel.format.as_ipc_str(),
        );
        self.clear_panel.open = false;
        self.query_edit.focus(window, cx);
        self.dispatch_cmd(
            "ClearHistory",
            KernelCommand::Summon {
                tool_id: CLIPBOARD_TOOL_ID,
                payload,
            },
            true,
            cx,
        );
    }

    pub(super) fn handle_row_mouse_down(
        &mut self,
        idx: usize,
        entry_id: i64,
        pos: Point<Pixels>,
        mods: Modifiers,
        cx: &mut Context<Self>,
    ) {
        if !self.history_ready() || self.entries.get(idx).map(|entry| entry.id) != Some(entry_id) {
            return;
        }
        let gesture = RowGesture::new(self.explicit_multi_select, mods.control, mods.shift);
        let arm_drag = gesture == RowGesture::Focus && !self.in_multi_select();
        self.reset_pointer();
        let changed = apply_row_click(
            &self.entries,
            idx,
            gesture,
            &mut self.selected_ids,
            &mut self.selected_idx,
            &mut self.selection_anchor,
        );
        if arm_drag {
            self.pointer = RowPointer::Pressed(entry_id, pos);
        }
        if changed {
            self.schedule_selected_detail(cx);
        }
        cx.notify();
    }

    pub(super) fn select_all_loaded(&mut self, cx: &mut Context<Self>) {
        if self.history_ready() && apply_select_all(&self.entries, &mut self.selected_ids) {
            self.reset_pointer();
            cx.notify();
        }
    }

    pub(super) fn clear_selection(&mut self, cx: &mut Context<Self>) {
        if self.in_multi_select() {
            self.reset_pointer();
            self.explicit_multi_select = false;
            self.selected_ids.clear();
            self.selection_anchor = self.selected_idx;
            cx.notify();
        }
    }

    fn move_selection_vertical(&mut self, delta: isize, shift: bool, cx: &mut Context<Self>) {
        let prev = self.selected_idx;
        if apply_vertical_move(
            &self.entries,
            delta,
            shift,
            self.explicit_multi_select,
            &mut self.selected_ids,
            &mut self.selected_idx,
            &mut self.selection_anchor,
        ) {
            self.reset_pointer();
            self.scroll_handle
                .scroll_to_item(self.selected_idx, ScrollStrategy::Nearest);
            if self.selected_idx != prev {
                self.schedule_selected_detail(cx);
            }
            cx.notify();
        }
    }

    fn capture_history(&mut self, ev: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        if self.clear_panel.open {
            if ev.keystroke.key == "escape" && !self.query_edit.composing(cx) {
                self.close_clear_panel(window, cx);
                cx.stop_propagation();
            }
            return;
        }
        if self.tab != DrawerTab::History
            || self.input_mode != InlineInputMode::Search
            || self.query_edit.composing(cx)
        {
            return;
        }
        let mods = &ev.keystroke.modifiers;
        let key = ev.keystroke.key.as_str();
        let list_shortcut = allow_history_list_shortcut(self.tab, self.input_mode, &self.query, self.in_multi_select());
        if !mods.control && !mods.alt && !mods.platform && !mods.function {
            match key {
                "tab" if self.in_multi_select() => {
                    if mods.shift { window.focus_prev(cx); } else { window.focus_next(cx); }
                    cx.stop_propagation();
                    return;
                }
                "escape" if self.in_multi_select() && self.confirm_remove_rule_id.is_none() => {
                    self.clear_selection(cx);
                    self.query_edit.focus(window, cx);
                    cx.stop_propagation();
                    return;
                }
                "up" | "down" => {
                    if !self.query_edit.is_focused(window, cx) {
                        self.focus_handle.focus(window, cx);
                    }
                    let delta = if key == "up" { -1 } else { 1 };
                    self.move_selection_vertical(delta, mods.shift, cx);
                    cx.stop_propagation();
                    return;
                }
                // Let focused buttons receive the Enter down/up pair for activation.
                "enter" if !mods.shift && (self.focus_handle.is_focused(window)
                    || self.query_edit.is_focused(window, cx)) => {
                    if !ev.is_held {
                        self.paste_selected(cx);
                    }
                    cx.stop_propagation();
                    return;
                }
                "delete" if !mods.shift => {
                    if list_shortcut {
                        if !ev.is_held {
                            self.delete_selected(cx);
                        }
                        cx.stop_propagation();
                    }
                    return;
                }
                _ => {}
            }
        }
        if mods.control
            && !mods.shift
            && !mods.alt
            && !mods.platform
            && !mods.function
            && key.eq_ignore_ascii_case("a")
            && list_shortcut
        {
            self.select_all_loaded(cx);
            cx.stop_propagation();
        }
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
        let shift = ev.keystroke.modifiers.shift;
        if self.clear_panel.open && key != "escape" { return; }
        match key {
            "escape" => match next_escape_action(
                self.clear_panel.open,
                self.confirm_remove_rule_id.is_some(),
                self.input_mode,
                self.tab,
                self.in_multi_select(),
                !self.query.is_empty(),
            ) {
                EscapeAction::CloseClearPanel => self.close_clear_panel(window, cx),
                EscapeAction::CancelRuleConfirm => {
                    self.confirm_remove_rule_id = None;
                    cx.notify();
                }
                EscapeAction::CancelInlineInput => {
                    self.input_mode = InlineInputMode::Search;
                    self.inline_buffer.clear();
                    self.inline_edit.clear_composition("", window, cx);
                    self.query_edit.focus(window, cx);
                    cx.notify();
                }
                EscapeAction::ExitMultiSelect => self.clear_selection(cx),
                EscapeAction::ClearQuery => {
                    self.query.clear();
                    self.query_edit.clear_composition("", window, cx);
                    self.change_search(Duration::ZERO, cx);
                }
                EscapeAction::Dismiss => self.dismiss_and_close(window, cx),
            },
            "tab" => {
                if self.tab == DrawerTab::Phrases {
                    self.input_mode = match self.input_mode {
                        InlineInputMode::RuleTrigger => InlineInputMode::RuleLabel,
                        InlineInputMode::RuleLabel => InlineInputMode::RuleReplacement,
                        _ => InlineInputMode::RuleTrigger,
                    };
                } else {
                    self.select_tab(DrawerTab::Phrases);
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
                let delta = -(self.selected_idx as isize);
                self.move_selection_vertical(delta, shift, cx);
            }
            "end" if self.tab == DrawerTab::History && !self.entries.is_empty() => {
                let delta = self.entries.len().saturating_sub(1 + self.selected_idx) as isize;
                self.move_selection_vertical(delta, shift, cx);
            }
            "pageup" if self.tab == DrawerTab::History && !self.entries.is_empty() => {
                self.move_selection_vertical(-6, shift, cx);
            }
            "pagedown" if self.tab == DrawerTab::History && !self.entries.is_empty() => {
                self.move_selection_vertical(6, shift, cx);
            }
            "up" if self.tab == DrawerTab::History => self.move_selection_vertical(-1, shift, cx),
            "down" if self.tab == DrawerTab::History => self.move_selection_vertical(1, shift, cx),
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

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum EscapeAction {
    CloseClearPanel,
    CancelRuleConfirm,
    CancelInlineInput,
    ExitMultiSelect,
    ClearQuery,
    Dismiss,
}

pub(super) fn reconcile_selection_after_refresh(
    entries: &[ClipboardEntry],
    selected_ids: &mut BTreeSet<i64>,
    selected_idx: &mut usize,
    selection_anchor: &mut usize,
) {
    if entries.is_empty() {
        selected_ids.clear();
        *selected_idx = 0;
        *selection_anchor = 0;
        return;
    }
    let max_idx = entries.len() - 1;
    *selected_idx = (*selected_idx).min(max_idx);
    *selection_anchor = (*selection_anchor).min(max_idx);
    if !selected_ids.is_empty() {
        let loaded: BTreeSet<_> = entries.iter().map(|e| e.id).collect();
        selected_ids.retain(|id| loaded.contains(id));
    }
}

fn multi_select_active(explicit: bool, selected_ids: &BTreeSet<i64>) -> bool {
    explicit || !selected_ids.is_empty()
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum RowGesture {
    Focus,
    Toggle,
    CtrlToggle,
    Range { additive: bool },
}

impl RowGesture {
    fn new(explicit: bool, ctrl: bool, shift: bool) -> Self {
        if shift {
            Self::Range { additive: ctrl }
        } else if explicit {
            Self::Toggle
        } else if ctrl {
            Self::CtrlToggle
        } else {
            Self::Focus
        }
    }
}

fn apply_row_click(
    entries: &[ClipboardEntry],
    idx: usize,
    gesture: RowGesture,
    selected_ids: &mut BTreeSet<i64>,
    selected_idx: &mut usize,
    selection_anchor: &mut usize,
) -> bool {
    let Some(entry) = entries.get(idx) else {
        return false;
    };
    let prev_idx = *selected_idx;
    if let RowGesture::Range { additive } = gesture {
        let anchor = (*selection_anchor).min(entries.len() - 1);
        let (start, end) = if anchor <= idx { (anchor, idx) } else { (idx, anchor) };
        if !additive {
            selected_ids.clear();
        }
        for item in &entries[start..=end] {
            selected_ids.insert(item.id);
        }
        *selected_idx = idx;
    } else if gesture != RowGesture::Focus {
        if gesture == RowGesture::CtrlToggle && selected_ids.is_empty() && *selected_idx != idx {
            if let Some(prev) = entries.get(*selected_idx) {
                selected_ids.insert(prev.id);
            }
        }
        if !selected_ids.remove(&entry.id) {
            selected_ids.insert(entry.id);
        }
        *selected_idx = idx;
        *selection_anchor = idx;
    } else {
        selected_ids.clear();
        *selected_idx = idx;
        *selection_anchor = idx;
    }
    *selected_idx != prev_idx
}

fn apply_vertical_move(
    entries: &[ClipboardEntry],
    delta: isize,
    shift: bool,
    explicit: bool,
    selected_ids: &mut BTreeSet<i64>,
    selected_idx: &mut usize,
    selection_anchor: &mut usize,
) -> bool {
    if entries.is_empty() {
        return false;
    }
    let max_idx = entries.len() - 1;
    let cur = (*selected_idx).min(max_idx);
    let next = if delta < 0 {
        cur.saturating_sub(delta.unsigned_abs())
    } else {
        (cur + delta as usize).min(max_idx)
    };
    if shift {
        let anchor = (*selection_anchor).min(max_idx);
        let (start, end) = if anchor <= next { (anchor, next) } else { (next, anchor) };
        selected_ids.clear();
        for item in &entries[start..=end] {
            selected_ids.insert(item.id);
        }
        *selected_idx = next;
    } else {
        if !explicit {
            selected_ids.clear();
        }
        *selected_idx = next;
        *selection_anchor = next;
    }
    true
}

fn apply_select_all(entries: &[ClipboardEntry], selected_ids: &mut BTreeSet<i64>) -> bool {
    if entries.is_empty() {
        return false;
    }
    for item in entries {
        selected_ids.insert(item.id);
    }
    true
}

fn resolve_delete_targets(
    entries: &[ClipboardEntry],
    selected_ids: &BTreeSet<i64>,
    selected_idx: usize,
    explicit: bool,
) -> Vec<i64> {
    if multi_select_active(explicit, selected_ids) {
        return selected_ids.iter().copied().collect();
    }
    entries
        .get(selected_idx)
        .map(|e| sanitize_delete_ids(&[e.id]))
        .unwrap_or_default()
}

fn allow_history_list_shortcut(
    tab: DrawerTab,
    input_mode: InlineInputMode,
    query: &str,
    in_multi_select: bool,
) -> bool {
    tab == DrawerTab::History
        && input_mode == InlineInputMode::Search
        && (query.is_empty() || in_multi_select)
}

fn next_escape_action(
    clear_panel_open: bool,
    has_rule_confirm: bool,
    input_mode: InlineInputMode,
    tab: DrawerTab,
    has_multi_select: bool,
    query_non_empty: bool,
) -> EscapeAction {
    if clear_panel_open {
        EscapeAction::CloseClearPanel
    } else if has_rule_confirm {
        EscapeAction::CancelRuleConfirm
    } else if matches!(input_mode, InlineInputMode::Rename(_) | InlineInputMode::Group(_)) {
        EscapeAction::CancelInlineInput
    } else if tab == DrawerTab::History && has_multi_select {
        EscapeAction::ExitMultiSelect
    } else if tab == DrawerTab::History && query_non_empty {
        EscapeAction::ClearQuery
    } else {
        EscapeAction::Dismiss
    }
}

impl Focusable for ClipboardDrawerView {
    fn focus_handle(&self, _cx: &App) -> FocusHandle {
        self.focus_handle.clone()
    }
}

#[cfg(test)]
mod selection_tests {
    use super::*;

    pub(super) fn sample_entries(ids: &[i64]) -> Vec<ClipboardEntry> {
        ids.iter()
            .map(|&id| ClipboardEntry {
                id,
                kind: "text".into(),
                preview: format!("item-{id}"),
                name: String::new(),
                pinned: false,
                group: String::new(),
                time: 1_700_000_000 + id,
                width: 0,
                height: 0,
                has_thumb: false,
                file_count: 0,
                parent_dir: String::new(),
            })
            .collect()
    }

    #[test]
    fn explicit_checkboxes_toggle_without_adding_keyboard_focus_and_keep_shift_anchor() {
        let entries = sample_entries(&[10, 20, 30, 40, 50]);
        let mut selected = BTreeSet::new();
        let (mut idx, mut anchor) = (0, 0);
        let click = RowGesture::new(true, false, false);
        let ctrl = RowGesture::new(true, true, false);
        assert_eq!(click, RowGesture::Toggle);
        assert_eq!(click, ctrl);
        assert!(apply_row_click(&entries, 3, click, &mut selected, &mut idx, &mut anchor));
        assert_eq!(selected, BTreeSet::from([40]));
        assert!(!apply_row_click(&entries, 3, ctrl, &mut selected, &mut idx, &mut anchor));
        assert!(selected.is_empty());
        assert!(apply_row_click(&entries, 1, ctrl, &mut selected, &mut idx, &mut anchor));
        assert_eq!(selected, BTreeSet::from([20]));

        assert!(apply_vertical_move(&entries, 3, false, true, &mut selected, &mut idx, &mut anchor));
        assert_eq!((idx, anchor), (4, 4));
        assert_eq!(selected, BTreeSet::from([20]));
        let additive_range = RowGesture::new(true, true, true);
        assert!(apply_row_click(&entries, 3, additive_range, &mut selected, &mut idx, &mut anchor));
        assert_eq!(selected, BTreeSet::from([20, 40, 50]));
        assert!(apply_vertical_move(&entries, -1, true, true, &mut selected, &mut idx, &mut anchor));
        assert_eq!((idx, anchor), (2, 4));
        assert_eq!(selected, BTreeSet::from([30, 40, 50]));
        let refreshed = sample_entries(&[20, 10]);
        reconcile_selection_after_refresh(&refreshed, &mut selected, &mut idx, &mut anchor);
        assert!(selected.is_empty());
        assert!(resolve_delete_targets(&refreshed, &selected, idx, true).is_empty());
        assert_eq!(resolve_delete_targets(&refreshed, &selected, idx, false), vec![10]);
    }

    #[test]
    fn hover_switches_rows_without_carrying_actions_or_accepting_stale_leave() {
        use panels::RowActionKind::{Paste, Pin};
        use RowPointer::*;
        let mut pointer = Idle;
        assert!(!pointer.update_hover(70, false, true));
        assert!(pointer.update_hover(70, true, true));
        pointer = Hover(70, Some(Paste));
        assert!(!pointer.update_hover(70, true, true));
        assert_eq!(pointer, Hover(70, Some(Paste)));
        assert!(pointer.update_hover(71, true, true));
        assert_eq!(pointer, Hover(71, None));
        pointer = Hover(71, Some(Pin));
        assert!(!pointer.update_hover(70, false, true));
        assert_eq!(pointer, Hover(71, Some(Pin)));
        assert!(pointer.update_hover(71, true, false));
        assert_eq!(pointer, Idle);
        assert!(!pointer.update_hover(70, true, false));
        assert!(pointer.update_hover(70, true, true));
        assert!(pointer.update_hover(70, false, true));
        assert_eq!(pointer, Idle);
        for mut drag in [Pressed(70, Point::default()), Dragging] {
            assert!(!drag.update_hover(70, false, false));
            assert!(!drag.update_hover(71, true, true));
            assert!(drag.drag_active());
            drag.release_drag();
            assert_eq!(drag, Idle);
        }
    }

    #[test]
    fn plain_ctrl_and_shift_clicks_follow_multiselect_contract() {
        let entries = sample_entries(&[10, 20, 30, 40, 50]);
        let mut selected = BTreeSet::new();
        let mut idx = 1usize;
        let mut anchor = 1usize;

        // First Ctrl+click includes original selected_idx (20) and toggles clicked row (40).
        assert!(apply_row_click(&entries, 3, RowGesture::new(false, true, false), &mut selected, &mut idx, &mut anchor));
        assert_eq!(selected.iter().copied().collect::<Vec<_>>(), vec![20, 40]);
        assert_eq!((idx, anchor), (3, 3));

        // Second Ctrl+click on 40 removes it while keeping 20.
        assert!(!apply_row_click(&entries, 3, RowGesture::new(false, true, false), &mut selected, &mut idx, &mut anchor));
        assert_eq!(selected.iter().copied().collect::<Vec<_>>(), vec![20]);

        // Plain left click clears multi-select and syncs idx = anchor.
        assert!(apply_row_click(&entries, 2, RowGesture::new(false, false, false), &mut selected, &mut idx, &mut anchor));
        assert!(selected.is_empty());
        assert_eq!((idx, anchor), (2, 2));

        // Shift+click forward selects anchor..=idx without moving anchor.
        assert!(apply_row_click(&entries, 4, RowGesture::new(false, false, true), &mut selected, &mut idx, &mut anchor));
        assert_eq!(selected.iter().copied().collect::<Vec<_>>(), vec![30, 40, 50]);
        assert_eq!((idx, anchor), (4, 2));

        // Shift+click backward crosses anchor and selects idx..=anchor.
        assert!(apply_row_click(&entries, 0, RowGesture::new(false, false, true), &mut selected, &mut idx, &mut anchor));
        assert_eq!(selected.iter().copied().collect::<Vec<_>>(), vec![10, 20, 30]);
        assert_eq!((idx, anchor), (0, 2));

        // Ctrl+click on same focused row from empty selection toggles it on, then off.
        selected.clear();
        idx = 1;
        anchor = 1;
        assert!(!apply_row_click(&entries, 1, RowGesture::new(false, true, false), &mut selected, &mut idx, &mut anchor));
        assert_eq!(selected.iter().copied().collect::<Vec<_>>(), vec![20]);
        assert!(!apply_row_click(&entries, 1, RowGesture::new(false, true, false), &mut selected, &mut idx, &mut anchor));
        assert!(selected.is_empty());
    }

    #[test]
    fn shift_arrows_select_bidirectional_range_and_plain_arrows_reset() {
        let entries = sample_entries(&[1, 2, 3, 4]);
        let mut selected = BTreeSet::new();
        let mut idx = 2usize;
        let mut anchor = 2usize;

        assert!(apply_vertical_move(&entries, -1, true, false, &mut selected, &mut idx, &mut anchor));
        assert_eq!(selected.iter().copied().collect::<Vec<_>>(), vec![2, 3]);
        assert_eq!((idx, anchor), (1, 2));

        assert!(apply_vertical_move(&entries, 1, true, false, &mut selected, &mut idx, &mut anchor));
        assert_eq!(selected.iter().copied().collect::<Vec<_>>(), vec![3]);
        assert_eq!((idx, anchor), (2, 2));

        assert!(apply_vertical_move(&entries, 1, true, false, &mut selected, &mut idx, &mut anchor));
        assert_eq!(selected.iter().copied().collect::<Vec<_>>(), vec![3, 4]);
        assert_eq!((idx, anchor), (3, 2));

        // Plain arrow resets multi-select and re-anchors.
        assert!(apply_vertical_move(&entries, -1, false, false, &mut selected, &mut idx, &mut anchor));
        assert!(selected.is_empty());
        assert_eq!((idx, anchor), (2, 2));
    }

    #[test]
    fn shortcuts_escape_priority_and_refresh_reconcile_edge_cases() {
        let entries = sample_entries(&[101, 102, 103]);
        let mut selected = BTreeSet::new();
        let active = multi_select_active(false, &selected);
        assert!(allow_history_list_shortcut(DrawerTab::History, InlineInputMode::Search, "", active));
        assert!(!allow_history_list_shortcut(DrawerTab::History, InlineInputMode::Search, "abc", active));
        assert!(!allow_history_list_shortcut(DrawerTab::Phrases, InlineInputMode::Search, "", active));
        assert!(!allow_history_list_shortcut(DrawerTab::History, InlineInputMode::Rename(101), "", active));

        assert!(apply_select_all(&entries, &mut selected));
        assert_eq!(selected.len(), 3);
        // Once multi-select is active, Ctrl+A / Delete stay enabled even when query is non-empty.
        let active = multi_select_active(false, &selected);
        assert!(allow_history_list_shortcut(DrawerTab::History, InlineInputMode::Search, "abc", active));
        assert_eq!(resolve_delete_targets(&entries, &selected, 0, false), vec![101, 102, 103]);

        // Refresh prunes vanished IDs and clamps out-of-bounds indices.
        let smaller = sample_entries(&[102]);
        let (mut idx, mut anchor) = (5usize, 4usize);
        reconcile_selection_after_refresh(&smaller, &mut selected, &mut idx, &mut anchor);
        assert_eq!(selected.iter().copied().collect::<Vec<_>>(), vec![102]);
        assert_eq!((idx, anchor), (0, 0));

        // Empty list clears all transient selection safely.
        reconcile_selection_after_refresh(&[], &mut selected, &mut idx, &mut anchor);
        assert!(selected.is_empty());
        assert_eq!((idx, anchor), (0, 0));
        assert!(!apply_row_click(&[], 0, RowGesture::new(false, false, false), &mut selected, &mut idx, &mut anchor));
        assert!(!apply_vertical_move(&[], 1, true, false, &mut selected, &mut idx, &mut anchor));
        assert!(!apply_select_all(&[], &mut selected));
        assert!(resolve_delete_targets(&[], &selected, 0, false).is_empty());

        // Single-item delete fallback when selected_ids is empty.
        assert_eq!(resolve_delete_targets(&entries, &selected, 1, false), vec![102]);
        assert!(resolve_delete_targets(&entries, &selected, 9, false).is_empty());

        // Esc priority: clear_panel -> confirm_remove -> inline_input -> multi_select -> query -> dismiss.
        assert_eq!(
            next_escape_action(true, true, InlineInputMode::Rename(1), DrawerTab::History, true, true),
            EscapeAction::CloseClearPanel
        );
        assert_eq!(
            next_escape_action(false, true, InlineInputMode::Search, DrawerTab::Phrases, false, false),
            EscapeAction::CancelRuleConfirm
        );
        assert_eq!(
            next_escape_action(false, false, InlineInputMode::Group(1), DrawerTab::History, true, true),
            EscapeAction::CancelInlineInput
        );
        assert_eq!(
            next_escape_action(false, false, InlineInputMode::Search, DrawerTab::History, true, true),
            EscapeAction::ExitMultiSelect
        );
        assert_eq!(
            next_escape_action(false, false, InlineInputMode::Search, DrawerTab::History, false, true),
            EscapeAction::ClearQuery
        );
        assert_eq!(
            next_escape_action(false, false, InlineInputMode::RuleTrigger, DrawerTab::Phrases, false, false),
            EscapeAction::Dismiss
        );
        assert_eq!(
            next_escape_action(false, false, InlineInputMode::Search, DrawerTab::History, false, false),
            EscapeAction::Dismiss
        );
    }
}
