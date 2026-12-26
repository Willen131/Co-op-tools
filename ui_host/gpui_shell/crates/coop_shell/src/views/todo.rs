// Purpose: Native To Do and offline .ctpack backup/sync GPUI window backed by ToolId::TodoSync (28).
// Entry: TodoWindowView, open_todo(), AuxiliarySurfaceView impl for AuxiliarySurfaceKind::TodoWindow.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/todo.rs (N-05 WRITE_LOCK).
// Ownership: Owns view filters, draft task form, and async Todo.Reply pipe exchanges; DB stays in host.
// Thread: UI-Thread GPUI render/events; Kernel.v1 and Todo.Reply named pipes execute off UI thread.
// Failure: Reports honest IPC/pipe errors; zero network sync, zero fake tasks, never reads real AppData.

#[path = "todo_client.rs"]
pub mod client;
#[path = "todo_i18n.rs"]
mod i18n_local;

use std::cell::RefCell;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;
use std::time::Duration;

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, px, AnyElement, App, AppContext as _, Context, FocusHandle, Focusable, InteractiveElement, IntoElement,
    KeyDownEvent, ParentElement, Render, ScrollStrategy, SharedString, StatefulInteractiveElement as _, Styled as _,
    UniformListScrollHandle, Window,
};

use crate::assets::coop_icon;
use crate::kernel_ipc::{KernelCommand, KernelIpcOutcome, KernelStatus};
use crate::primitives::{coop_button, coop_keycap_row, coop_virtual_list_shell, ButtonKind};
use crate::theme::{apply_gpui_theme, CoopThemeTokens};
use crate::typography::{tabular_num_features, CoopTypographyExt};
use crate::views::{AuxiliarySurfaceKind, AuxiliarySurfaceView, SharedShellContext};
use crate::win32_host::build_auxiliary_window_options;

use client::{
    acrylic_palette, apply_acrylic_backdrop, build_add_payload, build_list_payload,
    build_pack_inspect_payload, build_pack_sync_status_payload, build_stats_payload,
    build_task_op_payload, center_window_on_cursor_monitor, expected_host_pid, is_main_visible,
    next_reply_id, set_window_title, TodoActionGate, TodoListResponse, TodoReplyServer,
    TodoSmartView, TodoStatsResponse, TodoTaskItem, TODO_TOOL_ID,
};
use i18n_local::{
    format_pack_summary, format_status as format_todo_status, smart_view_label, text as todo_text,
    window_title as todo_window_title, TodoStatus, TodoText,
};

const TODO_W: f32 = 880.0;
const TODO_H: f32 = 620.0;

struct PendingTodoOpen {
    pending_show: Option<SharedShellContext>,
}

thread_local! {
    static OPENING_TODO: RefCell<Option<PendingTodoOpen>> = const { RefCell::new(None) };
}

struct OpeningTodoGuard;

impl OpeningTodoGuard {
    fn begin() -> Option<Self> {
        OPENING_TODO.with(|slot| {
            let mut slot = slot.borrow_mut();
            if slot.is_some() {
                return None;
            }
            *slot = Some(PendingTodoOpen { pending_show: None });
            Some(Self)
        })
    }

    fn queue_pending_show(ctx: SharedShellContext) {
        OPENING_TODO.with(|slot| {
            if let Some(pending) = slot.borrow_mut().as_mut() {
                pending.pending_show = Some(ctx);
            }
        });
    }

    fn take_pending_show(&self) -> Option<SharedShellContext> {
        OPENING_TODO.with(|slot| slot.borrow_mut().as_mut()?.pending_show.take())
    }
}

impl Drop for OpeningTodoGuard {
    fn drop(&mut self) {
        OPENING_TODO.with(|slot| slot.borrow_mut().take());
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum TodoInputTarget {
    NewTaskTitle,
    SearchQuery,
    PackPath,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum StatusFilter {
    Open,
    Done,
    All,
}

impl StatusFilter {
    fn api_str(self) -> &'static str {
        match self {
            Self::Open => "open",
            Self::Done => "done",
            Self::All => "all",
        }
    }
}

use crate::views::clipboard::fields::{Edit, Field};
pub struct TodoWindowView {
    draft_edit: Field,
    search_edit: Field,
    pack_edit: Field,
    window_id: gpui_kit::WindowId,
    title: String,
    ctx: SharedShellContext,
    active_view: TodoSmartView,
    status_filter: StatusFilter,
    input_target: TodoInputTarget,
    search_query: String,
    draft_title: String,
    draft_important: bool,
    draft_my_day: bool,
    draft_due: Option<&'static str>,
    pack_panel_open: bool,
    pack_path_input: String,
    pack_result_text: String,
    stats: TodoStatsResponse,
    tasks: Vec<TodoTaskItem>,
    selected_idx: usize,
    confirm_delete_id: Option<String>,
    scroll_handle: UniformListScrollHandle,
    focus_handle: FocusHandle,
    fetch_gen: Arc<AtomicU64>,
    gate: TodoActionGate,
    status: TodoStatus,
    feedback_text: Option<String>,
    feedback_rev: u64,
    _activation_sub: gpui_kit::Subscription,
}

pub fn open_todo(ctx: SharedShellContext, cx: &mut App) {
    cx.defer(move |cx| open_todo_after_dispatch(ctx, cx));
}

fn open_todo_after_dispatch(ctx: SharedShellContext, cx: &mut App) {
    if crate::views::activate::<TodoWindowView>(&ctx, cx) {
        return;
    }
    let Some(guard) = OpeningTodoGuard::begin() else {
        if !ctx.prewarming {
            OpeningTodoGuard::queue_pending_show(ctx);
        }
        return;
    };

    let tokens = ctx.tokens();
    apply_gpui_theme(&tokens, cx);
    let title = todo_window_title(&ctx.i18n);
    let mut opts = build_auxiliary_window_options(&title, TODO_W, TODO_H, !ctx.prewarming, cx);

    crate::views::prepare_window(&ctx, &mut opts);
    let task = gpui_kit::open_window(opts, cx, move |window, cx| {
        crate::views::install_close_handler(window, cx);
        cx.new(|cx| TodoWindowView::new(ctx, window, cx))
    });
    cx.spawn(async move |cx| {
        let res = task.await;
        let pending = guard.take_pending_show();
        drop(guard);
        if let Err(err) = res {
            crate::trace(&format!("todo open_window failed: {err:?}"));
            eprintln!("todo open_window failed: {err:?}");
            let _ = cx.update(|cx| {
                if !is_main_visible() && cx.windows().len() <= 1 {
                    cx.quit();
                }
            });
        } else if let Some(next_ctx) = pending {
            let _ = cx.update(|cx| open_todo_after_dispatch(next_ctx, cx));
        }
    })
    .detach();
}

impl TodoWindowView {
    pub fn new(ctx: SharedShellContext, window: &mut Window, cx: &mut Context<Self>) -> Self {
        let tokens = ctx.tokens();
        let window_id = window.window_handle().window_id();
        let title = todo_window_title(&ctx.i18n);
        let _ = apply_acrylic_backdrop(&title, tokens.dark);
        let focus_handle = cx.focus_handle();
        let prewarming = ctx.prewarming;
        if !prewarming {
            let _ = center_window_on_cursor_monitor(window_id, &title, cx);
            focus_handle.focus(window, cx);
        }
        let _activation_sub = cx.observe_window_activation(window, |this, window, cx| {
            if !window.is_window_active() && this.confirm_delete_id.take().is_some() {
                if this.status == TodoStatus::ConfirmDelete {
                    this.set_status(TodoStatus::Loaded(this.tasks.len()));
                }
                cx.notify();
            }
        });
        let mut view = Self {
            pack_edit: Field::new(
                todo_text(TodoText::PackPathPlaceholder, &ctx.i18n),
                1,
                window,
                cx,
                |this, event, _window, _cx| match event {
                    Edit::Focus => {
                        this.input_target = TodoInputTarget::PackPath;
                    }
                    Edit::Changed(value) => {
                        this.pack_path_input = value;
                    }
                    Edit::Submit => this.run_pack_action(false, _cx),
                },
            ),
            search_edit: Field::new(
                todo_text(TodoText::SearchPlaceholder, &ctx.i18n),
                1,
                window,
                cx,
                |this, event, _window, _cx| match event {
                    Edit::Focus => {
                        this.input_target = TodoInputTarget::SearchQuery;
                    }
                    Edit::Changed(value) => {
                        this.search_query = value;
                        this.fetch_tasks(_cx);
                    }
                    Edit::Submit => this.fetch_tasks(_cx),
                },
            ),
            draft_edit: Field::new(
                todo_text(TodoText::NewTaskPlaceholder, &ctx.i18n),
                1,
                window,
                cx,
                |this, event, _window, _cx| match event {
                    Edit::Focus => {
                        this.input_target = TodoInputTarget::NewTaskTitle;
                    }
                    Edit::Changed(value) => {
                        this.draft_title = value;
                    }
                    Edit::Submit => this.submit_new_task(_cx),
                },
            ),
            window_id,
            title,
            ctx,
            active_view: TodoSmartView::MyDay,
            status_filter: StatusFilter::Open,
            input_target: TodoInputTarget::NewTaskTitle,
            search_query: String::new(),
            draft_title: String::new(),
            draft_important: false,
            draft_my_day: true,
            draft_due: None,
            pack_panel_open: false,
            pack_path_input: String::new(),
            pack_result_text: String::new(),
            stats: TodoStatsResponse::default(),
            tasks: Vec::new(),
            selected_idx: 0,
            confirm_delete_id: None,
            scroll_handle: UniformListScrollHandle::new(),
            focus_handle,
            fetch_gen: Arc::new(AtomicU64::new(0)),
            gate: TodoActionGate::default(),
            status: TodoStatus::Loading,
            feedback_text: None,
            feedback_rev: 0,
            _activation_sub,
        };
        if !prewarming {
            view.draft_edit.focus(window, cx);
            view.refresh_all(cx);
        }
        view
    }

    fn set_status(&mut self, status: TodoStatus) {
        self.status = status;
    }

    fn show_feedback(&mut self, status: TodoStatus, cx: &mut Context<Self>) {
        self.feedback_rev = self.feedback_rev.wrapping_add(1);
        let rev = self.feedback_rev;
        self.feedback_text = Some(format_todo_status(status, &self.ctx.i18n));
        cx.notify();
        cx.spawn(async move |this, cx| {
            cx.background_executor().timer(Duration::from_millis(1400)).await;
            let _ = this.update(cx, |this, cx| {
                if this.feedback_rev == rev {
                    this.feedback_text = None;
                    cx.notify();
                }
            });
        })
        .detach();
    }

    fn finish_rpc(&mut self, is_mutation: bool, is_refresh_tail: bool, cx: &mut Context<Self>) {
        self.gate.end_rpc();
        if is_mutation {
            self.gate.end_mutation();
        }
        if is_refresh_tail && self.gate.end_refresh() {
            self.refresh_all(cx);
        }
    }

    fn run_todo_rpc<F>(
        &mut self,
        is_mutation: bool,
        is_refresh_tail: bool,
        payload_fn: impl FnOnce(&str) -> String,
        on_reply: F,
        cx: &mut Context<Self>,
    ) where
        F: FnOnce(&mut Self, Vec<u8>, &mut Context<Self>) + 'static,
    {
        let reply_id = next_reply_id();
        let server = match TodoReplyServer::create(&reply_id) {
            Ok(s) => s,
            Err(err) => {
                if is_mutation {
                    self.gate.end_mutation();
                }
                if is_refresh_tail {
                    let _ = self.gate.end_refresh();
                }
                self.set_status(TodoStatus::from_io_error(&err));
                cx.notify();
                return;
            }
        };
        let payload = payload_fn(&reply_id);
        let host_pid = expected_host_pid();
        let ipc_req = self.ctx.ipc.submit(KernelCommand::Summon { tool_id: TODO_TOOL_ID, payload });
        self.gate.begin_rpc();
        cx.notify();

        cx.spawn(async move |this, cx| {
            // Spawn reply listener concurrently before awaiting Kernel ACK so host can connect immediately.
            let reply_task = cx.background_executor().spawn(async move {
                server.wait_and_read(host_pid, Duration::from_secs(5))
            });
            match ipc_req.await {
                KernelIpcOutcome::Ack { status: KernelStatus::Ok, .. } => {
                    let reply = reply_task.await;
                    let _ = this.update(cx, |this, cx| {
                        this.finish_rpc(is_mutation, is_refresh_tail, cx);
                        match reply {
                            Ok(bytes) => on_reply(this, bytes, cx),
                            Err(err) => this.set_status(TodoStatus::from_io_error(&err)),
                        }
                        cx.notify();
                    });
                }
                KernelIpcOutcome::Ack { status, .. } => {
                    let _ = this.update(cx, |this, cx| {
                        this.finish_rpc(is_mutation, is_refresh_tail, cx);
                        this.set_status(TodoStatus::from_kernel_status(status));
                        cx.notify();
                    });
                }
                KernelIpcOutcome::TransportError { .. } => {
                    let _ = this.update(cx, |this, cx| {
                        this.finish_rpc(is_mutation, is_refresh_tail, cx);
                        this.set_status(TodoStatus::ServiceOffline);
                        cx.notify();
                    });
                }
            }
        })
        .detach();
    }

    fn refresh_all(&mut self, cx: &mut Context<Self>) {
        if !self.gate.try_begin_refresh() {
            return;
        }
        self.fetch_stats(cx);
        self.fetch_tasks_inner(true, cx);
    }

    fn fetch_stats(&mut self, cx: &mut Context<Self>) {
        let dir = self.ctx.data_dir.clone();
        self.run_todo_rpc(
            false,
            false,
            move |reply| build_stats_payload(reply, &dir),
            |this, bytes, _cx| match serde_json::from_slice::<TodoStatsResponse>(&bytes) {
                Ok(stats) => {
                    this.stats = stats;
                }
                Err(_) => this.set_status(TodoStatus::ReplyFailed),
            },
            cx,
        );
    }

    fn fetch_tasks(&mut self, cx: &mut Context<Self>) {
        self.fetch_tasks_inner(false, cx);
    }

    fn fetch_tasks_inner(&mut self, is_refresh_tail: bool, cx: &mut Context<Self>) {
        let gen = self.fetch_gen.fetch_add(1, Ordering::SeqCst) + 1;
        let gen_ref = Arc::clone(&self.fetch_gen);
        let dir = self.ctx.data_dir.clone();
        let view = self.active_view;
        let status = if view == TodoSmartView::Completed {
            "done"
        } else {
            self.status_filter.api_str()
        };
        let query = self.search_query.clone();
        self.run_todo_rpc(
            false,
            is_refresh_tail,
            move |reply| build_list_payload(view, status, &query, 200, reply, &dir),
            move |this, bytes, _cx| {
                if gen_ref.load(Ordering::SeqCst) != gen {
                    return;
                }
                match serde_json::from_slice::<TodoListResponse>(&bytes) {
                    Ok(resp) => {
                        let total = resp.total;
                        this.tasks = resp.tasks;
                        this.selected_idx = 0;
                        this.set_status(TodoStatus::Loaded(total));
                    }
                    Err(_) => this.set_status(TodoStatus::ReplyFailed),
                }
            },
            cx,
        );
    }

    fn submit_new_task(&mut self, cx: &mut Context<Self>) {
        let title = self.draft_title.trim().to_string();
        if title.is_empty() {
            self.set_status(TodoStatus::NeedTitle);
            cx.notify();
            return;
        }
        if !self.gate.try_begin_mutation() {
            return;
        }
        let dir = self.ctx.data_dir.clone();
        let imp = self.draft_important || self.active_view == TodoSmartView::Important;
        let my_day = self.draft_my_day || self.active_view == TodoSmartView::MyDay;
        let due = self.draft_due;
        self.draft_title.clear();
        self.run_todo_rpc(
            true,
            false,
            move |reply| build_add_payload(&title, "", due, imp, my_day, reply, &dir),
            |this, _bytes, cx| {
                this.set_status(TodoStatus::Added);
                this.show_feedback(TodoStatus::Added, cx);
                this.refresh_all(cx);
            },
            cx,
        );
    }

    fn toggle_task_done(&mut self, task_id: String, currently_done: bool, cx: &mut Context<Self>) {
        if !self.gate.try_begin_mutation() {
            return;
        }
        let dir = self.ctx.data_dir.clone();
        let op = if currently_done { "todo_reopen" } else { "todo_done" };
        self.run_todo_rpc(
            true,
            false,
            move |reply| build_task_op_payload(op, &task_id, reply, &dir),
            |this, _bytes, cx| {
                this.set_status(TodoStatus::Updated);
                this.show_feedback(TodoStatus::Updated, cx);
                this.refresh_all(cx);
            },
            cx,
        );
    }

    fn delete_task(&mut self, task_id: String, cx: &mut Context<Self>) {
        if !self.gate.try_begin_mutation() {
            return;
        }
        let dir = self.ctx.data_dir.clone();
        self.confirm_delete_id = None;
        self.run_todo_rpc(
            true,
            false,
            move |reply| build_task_op_payload("todo_delete", &task_id, reply, &dir),
            |this, _bytes, cx| {
                this.set_status(TodoStatus::Deleted);
                this.show_feedback(TodoStatus::Deleted, cx);
                this.refresh_all(cx);
            },
            cx,
        );
    }

    fn run_pack_action(&mut self, is_folder_sync: bool, cx: &mut Context<Self>) {
        let target = self.pack_path_input.trim().to_string();
        if target.is_empty() {
            self.set_status(TodoStatus::NeedPackPath);
            cx.notify();
            return;
        }
        if !self.gate.try_begin_mutation() {
            return;
        }
        let dir = self.ctx.data_dir.clone();
        self.run_todo_rpc(
            true,
            false,
            move |reply| {
                if is_folder_sync {
                    build_pack_sync_status_payload(&target, reply, &dir)
                } else {
                    build_pack_inspect_payload(&target, "", reply, &dir)
                }
            },
            |this, bytes, cx| {
                let (ok, summary) = format_pack_summary(&bytes, &this.ctx.i18n);
                this.pack_result_text = summary;
                let st = if ok { TodoStatus::PackChecked } else { TodoStatus::ActionFailed };
                this.set_status(st);
                if ok {
                    this.show_feedback(TodoStatus::PackChecked, cx);
                }
            },
            cx,
        );
    }

    fn handle_key_down(&mut self, ev: &KeyDownEvent, window: &mut Window, cx: &mut Context<Self>) {
        if self.draft_edit.composing(cx) || self.search_edit.composing(cx) || self.pack_edit.composing(cx) {
            return;
        }
        match ev.keystroke.key.as_str() {
            "escape" => {
                if self.confirm_delete_id.take().is_some() {
                    cx.notify();
                } else if self.pack_panel_open {
                    self.pack_panel_open = false;
                    self.input_target = TodoInputTarget::NewTaskTitle;
                    cx.notify();
                } else if !self.search_query.is_empty() {
                    self.search_query.clear();
                    self.fetch_tasks(cx);
                } else {
                    crate::views::dismiss(window, cx);
                }
            }
            "tab" => {
                self.input_target = match self.input_target {
                    TodoInputTarget::SearchQuery => TodoInputTarget::NewTaskTitle,
                    TodoInputTarget::NewTaskTitle if self.pack_panel_open => TodoInputTarget::PackPath,
                    _ => TodoInputTarget::SearchQuery,
                };
                match self.input_target {
                    TodoInputTarget::NewTaskTitle => self.draft_edit.focus(window, cx),
                    TodoInputTarget::PackPath => self.pack_edit.focus(window, cx),
                    TodoInputTarget::SearchQuery => self.search_edit.focus(window, cx),
                }
                cx.notify();
            }
            "up" => {
                if !self.tasks.is_empty() {
                    self.selected_idx = self.selected_idx.saturating_sub(1);
                    self.scroll_handle
                        .scroll_to_item(self.selected_idx, ScrollStrategy::Nearest);
                    cx.notify();
                }
            }
            "down" => {
                if !self.tasks.is_empty() {
                    self.selected_idx = (self.selected_idx + 1).min(self.tasks.len() - 1);
                    self.scroll_handle
                        .scroll_to_item(self.selected_idx, ScrollStrategy::Nearest);
                    cx.notify();
                }
            }
            _ => {}
        }
    }
}

impl AuxiliarySurfaceView for TodoWindowView {
    fn surface_kind() -> AuxiliarySurfaceKind {
        AuxiliarySurfaceKind::TodoWindow
    }

    fn apply_context(&mut self, ctx: &SharedShellContext, cx: &mut Context<Self>) {
        self.ctx = ctx.clone();
        let next_title = todo_window_title(&self.ctx.i18n);
        if next_title != self.title {
            let _ = set_window_title(self.window_id, &self.title, &next_title, cx);
            self.title = next_title;
        }
        let tokens = self.ctx.tokens();
        apply_gpui_theme(&tokens, cx);
        let _ = apply_acrylic_backdrop(&self.title, tokens.dark);
        if !ctx.prewarming {
            let _ = center_window_on_cursor_monitor(self.window_id, &self.title, cx);
            self.refresh_all(cx);
        }
        cx.notify();
    }
}

impl Focusable for TodoWindowView {
    fn focus_handle(&self, _cx: &App) -> FocusHandle {
        self.focus_handle.clone()
    }
}

impl TodoWindowView {
    fn render_sidebar(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let acrylic = acrylic_palette(tokens);
        let hover_bg = acrylic.hover;
        div()
            .flex()
            .flex_col()
            .justify_between()
            .w(px(220.0))
            .h_full()
            .p(px(12.0))
            .when(!rtl, |d| d.border_r_1())
            .when(rtl, |d| d.border_l_1())
            .border_color(acrylic.divider)
            .child(
                div()
                    .flex()
                    .flex_col()
                    .gap(px(4.0))
                    .children(TodoSmartView::ALL.into_iter().map(|view| {
                        let active = self.active_view == view;
                        let count = self.stats.count_for(view);
                        div()
                            .id(SharedString::from(format!("todo-nav-{}", view.api_name())))
                            .relative()
                            .cursor_pointer()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .items_center()
                            .justify_between()
                            .w_full()
                            .h(px(36.0))
                            .px(px(10.0))
                            .gap(px(6.0))
                            .rounded(px(tokens.radius_control))
                            .bg(if active { acrylic.selected } else { gpui_kit::hsla(0.0, 0.0, 0.0, 0.0) })
                            .hover(move |s| s.bg(hover_bg))
                            .when(active, |d| {
                                d.child(
                                    div()
                                        .absolute()
                                        .when(!rtl, |b| b.left(px(0.0)))
                                        .when(rtl, |b| b.right(px(0.0)))
                                        .top_1_2()
                                        .mt(px(-6.0))
                                        .w(px(2.5))
                                        .h(px(12.0))
                                        .rounded(px(1.25))
                                        .bg(tokens.accent),
                                )
                            })
                            .on_click(cx.listener(move |this, _, _, cx| {
                                this.active_view = view;
                                this.confirm_delete_id = None;
                                this.fetch_tasks(cx);
                            }))
                            .child(
                                div()
                                    .flex()
                                    .flex_row()
                                    .when(rtl, |d| d.flex_row_reverse())
                                    .items_center()
                                    .flex_1()
                                    .min_w_0()
                                    .gap(px(8.0))
                                    .child(coop_icon(view.icon(), 15.0).text_color(if active {
                                        tokens.text
                                    } else {
                                        tokens.text_2
                                    }))
                                    .child(
                                        div()
                                            .truncate()
                                            .text_ui_regular()
                                            .text_color(tokens.text)
                                            .when(rtl, |d| d.text_right())
                                            .child(smart_view_label(view, i18n)),
                                    ),
                            )
                            .child(
                                div()
                                    .flex_shrink_0()
                                    .text_caption_regular()
                                    .font_features(tabular_num_features())
                                    .text_color(if count == 0 { tokens.text_3 } else { tokens.text_2 })
                                    .child(format!("{count}")),
                            )
                    })),
            )
            .child(
                div()
                    .flex()
                    .flex_col()
                    .gap(px(6.0))
                    .pt(px(10.0))
                    .border_t_1()
                    .border_color(tokens.line)
                    .child(
                        div()
                            .truncate()
                            .text_caption_regular()
                            .text_color(tokens.text_3)
                            .when(rtl, |d| d.text_right())
                            .child(todo_text(TodoText::OfflineSyncTitle, i18n)),
                    )
                    .child(
                        coop_button(
                            "todo-toggle-pack",
                            todo_text(TodoText::InspectBackup, i18n),
                            Some("shield"),
                            if self.pack_panel_open {
                                ButtonKind::Secondary
                            } else {
                                ButtonKind::Ghost
                            },
                            tokens,
                        )
                        .on_click(cx.listener(|this, _, _, cx| {
                            this.pack_panel_open = !this.pack_panel_open;
                            if this.pack_panel_open {
                                this.input_target = TodoInputTarget::PackPath;
                            }
                            cx.notify();
                        })),
                    ),
            )
    }
}

fn render_todo_row(
    idx: usize,
    task: &TodoTaskItem,
    selected: bool,
    confirming_delete: bool,
    i18n: &crate::i18n::I18nCatalog,
    tokens: &CoopThemeTokens,
    entity: gpui_kit::WeakEntity<TodoWindowView>,
) -> AnyElement {
    let rtl = i18n.is_rtl();
    let task_id = task.id.clone();
    let task_id_del = task.id.clone();
    let completed = task.completed;
    let e_sel = entity.clone();
    let e_done = entity.clone();
    let e_del = entity;
    let mut meta_parts = Vec::new();
    if !task.due_date.is_empty() {
        meta_parts.push(format!("{} {}", todo_text(TodoText::DuePrefix, i18n), task.due_date));
    }
    if task.important {
        meta_parts.push(smart_view_label(TodoSmartView::Important, i18n).to_string());
    }
    if task.in_my_day {
        meta_parts.push(smart_view_label(TodoSmartView::MyDay, i18n).to_string());
    }
    if !task.steps.is_empty() {
        let done_steps = task.steps.iter().filter(|s| s.completed).count();
        meta_parts.push(format!("{done_steps}/{} {}", task.steps.len(), todo_text(TodoText::StepsUnit, i18n)));
    }
    let meta = if meta_parts.is_empty() {
        if completed {
            smart_view_label(TodoSmartView::Completed, i18n).to_string()
        } else {
            todo_text(TodoText::FilterOpen, i18n).to_string()
        }
    } else {
        meta_parts.join(" · ")
    };

    let acrylic = acrylic_palette(tokens);
    let hover_bg = acrylic.hover;
    let e_cancel = e_del.clone();
    div()
        .id(SharedString::from(format!("todo-row-{}-{idx}", task.id)))
        .relative()
        .flex()
        .flex_row()
        .when(rtl, |d| d.flex_row_reverse())
        .items_center()
        .justify_between()
        .w_full()
        .h(px(60.0))
        .px(px(14.0))
        .gap(px(10.0))
        .bg(if selected { acrylic.selected } else { gpui_kit::hsla(0.0, 0.0, 0.0, 0.0) })
        .border_b_1()
        .border_color(acrylic.divider)
        .hover(move |s| s.bg(hover_bg))
        .when(selected, |d| {
            d.child(
                div()
                    .absolute()
                    .when(!rtl, |b| b.left(px(0.0)))
                    .when(rtl, |b| b.right(px(0.0)))
                    .top_1_2()
                    .mt(px(-6.0))
                    .w(px(2.5))
                    .h(px(12.0))
                    .rounded(px(1.25))
                    .bg(tokens.text),
            )
        })
        .on_click(move |_, _, cx| {
            let _ = e_sel.update(cx, |this, cx| {
                this.selected_idx = idx;
                cx.notify();
            });
        })
        .child(
            div()
                .flex()
                .flex_row()
                .when(rtl, |d| d.flex_row_reverse())
                .items_center()
                .flex_1()
                .min_w_0()
                .gap(px(10.0))
                .child(
                    coop_button(
                        SharedString::from(format!("todo-done-{}", task.id)),
                        if completed {
                            todo_text(TodoText::Reopen, i18n).to_string()
                        } else {
                            i18n.tr("common.done", "Done")
                        },
                        Some(if completed { "refresh-cw" } else { "check" }),
                        if completed {
                            ButtonKind::Secondary
                        } else {
                            ButtonKind::Ghost
                        },
                        tokens,
                    )
                    .on_click(move |_, _, cx| {
                        let id = task_id.clone();
                        let _ = e_done.update(cx, |this, cx| this.toggle_task_done(id, completed, cx));
                    }),
                )
                .child(
                    div()
                        .flex()
                        .flex_col()
                        .flex_1()
                        .min_w_0()
                        .when(rtl, |d| d.items_end().text_right())
                        .gap(px(2.0))
                        .child(
                            div()
                                .max_w_full()
                                .truncate()
                                .text_ui_regular()
                                .text_color(if completed { tokens.text_3 } else { tokens.text })
                                .child(task.title.clone()),
                        )
                        .child(
                            div()
                                .max_w_full()
                                .truncate()
                                .text_caption_regular()
                                .text_color(tokens.text_2)
                                .child(meta),
                        ),
                ),
        )
        .child(
            div()
                .flex()
                .flex_row()
                .when(rtl, |d| d.flex_row_reverse())
                .items_center()
                .flex_shrink_0()
                .gap(px(4.0))
                .when(confirming_delete, |d| {
                    let cid = task.id.clone();
                    d.child(
                        coop_button(
                            SharedString::from(format!("todo-cancel-del-{cid}")),
                            i18n.tr("common.cancel", "Cancel"),
                            None,
                            ButtonKind::Ghost,
                            tokens,
                        )
                        .on_click(move |_, _, cx| {
                            let _ = e_cancel.update(cx, |this, cx| {
                                this.confirm_delete_id = None;
                                cx.notify();
                            });
                        }),
                    )
                })
                .child(
                    coop_button(
                        SharedString::from(format!("todo-del-{}", task.id)),
                        if confirming_delete {
                            i18n.tr("common.confirm", "Confirm")
                        } else {
                            i18n.tr("common.delete", "Delete")
                        },
                        None,
                        if confirming_delete {
                            ButtonKind::Secondary
                        } else {
                            ButtonKind::Ghost
                        },
                        tokens,
                    )
                    .on_click(move |_, _, cx| {
                        let id = task_id_del.clone();
                        let _ = e_del.update(cx, |this, cx| {
                            if this.confirm_delete_id.as_deref() == Some(id.as_str()) {
                                this.delete_task(id, cx);
                            } else {
                                this.confirm_delete_id = Some(id);
                                this.set_status(TodoStatus::ConfirmDelete);
                                cx.notify();
                            }
                        });
                    }),
                ),
        )
        .into_any_element()
}

impl TodoWindowView {
    fn render_quick_add(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let due_presets: [(Option<&'static str>, &'static str, TodoText); 4] = [
            (None, "none", TodoText::DueNone),
            (Some("today"), "today", TodoText::DueToday),
            (Some("tomorrow"), "tomorrow", TodoText::DueTomorrow),
            (Some("+3d"), "3d", TodoText::DuePlus3d),
        ];
        div()
            .flex()
            .flex_col()
            .w_full()
            .p(px(10.0))
            .gap(px(8.0))
            .rounded(px(tokens.radius_card))
            .bg(tokens.surface)
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .gap(px(8.0))
                    .child(
                        div()
                            .id("todo-draft-input")
                            .flex()
                            .items_center()
                            .flex_1()
                            .min_w_0()
                            .h(px(34.0))
                            .px(px(10.0))
                            .rounded(px(tokens.radius_control))
                            .bg(tokens.hover)
                            .border_1()
                            .border_color(if self.input_target == TodoInputTarget::NewTaskTitle {
                                tokens.text_2
                            } else {
                                tokens.btn_b
                            })
                            .child(self.draft_edit.element(tokens)),
                    )
                    .child(
                        coop_button(
                            "todo-add-btn",
                            todo_text(TodoText::AddTask, i18n),
                            Some("check"),
                            ButtonKind::Primary,
                            tokens,
                        )
                        .on_click(cx.listener(|this, _, _, cx| this.submit_new_task(cx))),
                    ),
            )
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .flex_wrap()
                    .items_center()
                    .gap(px(6.0))
                    .child(
                        coop_button(
                            "todo-draft-myday",
                            smart_view_label(TodoSmartView::MyDay, i18n),
                            Some("sun"),
                            if self.draft_my_day {
                                ButtonKind::Secondary
                            } else {
                                ButtonKind::Ghost
                            },
                            tokens,
                        )
                        .on_click(cx.listener(|this, _, _, cx| {
                            this.draft_my_day = !this.draft_my_day;
                            cx.notify();
                        })),
                    )
                    .child(
                        coop_button(
                            "todo-draft-imp",
                            smart_view_label(TodoSmartView::Important, i18n),
                            Some("tool-clean-paste"),
                            if self.draft_important {
                                ButtonKind::Secondary
                            } else {
                                ButtonKind::Ghost
                            },
                            tokens,
                        )
                        .on_click(cx.listener(|this, _, _, cx| {
                            this.draft_important = !this.draft_important;
                            cx.notify();
                        })),
                    )
                    .child(div().mx(px(4.)).w(px(1.)).h(px(18.)).bg(tokens.line))
                    .children(due_presets.into_iter().map(|(val, id_tag, key)| {
                        let active = self.draft_due == val;
                        coop_button(
                            SharedString::from(format!("todo-due-{id_tag}")),
                            todo_text(key, i18n),
                            None,
                            if active {
                                ButtonKind::Secondary
                            } else {
                                ButtonKind::Ghost
                            },
                            tokens,
                        )
                        .on_click(cx.listener(move |this, _, _, cx| {
                            this.draft_due = val;
                            cx.notify();
                        }))
                    })),
            )
    }

    fn render_pack_panel(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let acrylic = acrylic_palette(tokens);
        let focused = self.input_target == TodoInputTarget::PackPath;

        div()
            .flex().flex_col().w_full().p(px(10.0)).gap(px(8.0))
            .rounded(px(tokens.radius_card)).bg(acrylic.bar).border_b_1().border_color(tokens.text_2)
            .child(
                div().text_caption_regular().text_color(tokens.text_2)
                    .when(rtl, |d| d.text_right()).child(todo_text(TodoText::PackBanner, i18n)),
            )
            .child(
                div().flex().flex_row().when(rtl, |d| d.flex_row_reverse()).items_center().gap(px(6.0))
                    .child(
                        div()
                            .id("todo-pack-input")
                            .flex()
                            .items_center()
                            .flex_1()
                            .min_w_0()
                            .h(px(32.0))
                            .px(px(8.0))
                            .rounded(px(tokens.radius_control))
                            .bg(if focused {
                                acrylic.selected
                            } else {
                                gpui_kit::hsla(0.0, 0.0, 0.0, 0.0)
                            })
                            .border_b_1()
                            .border_color(if focused { tokens.text_2 } else { acrylic.divider })
                            .child(self.pack_edit.element(tokens)),
                    )
                    .child(
                        coop_button(
                            "todo-pack-inspect",
                            todo_text(TodoText::InspectFile, i18n),
                            Some("shield"),
                            ButtonKind::Secondary,
                            tokens,
                        )
                        .on_click(cx.listener(|this, _, _, cx| this.run_pack_action(false, cx))),
                    )
                    .child(
                        coop_button("todo-pack-sync", todo_text(TodoText::CheckFolder, i18n), Some("folder-open"), ButtonKind::Secondary, tokens)
                            .on_click(cx.listener(|this, _, _, cx| this.run_pack_action(true, cx))),
                    ),
            )
            .when(!self.pack_result_text.is_empty(), |this| {
                this.child(
                    div().w_full().p(px(8.0)).rounded(px(tokens.radius_control)).bg(tokens.bg)
                        .text_caption_regular().text_color(tokens.text_2)
                        .when(rtl, |d| d.text_right()).child(self.pack_result_text.clone()),
                )
            })
    }
}

impl Render for TodoWindowView {
    fn render(&mut self, _window: &mut Window, cx: &mut Context<Self>) -> impl IntoElement {
        self.draft_edit.sync(&self.draft_title, _window, cx);
        self.search_edit.sync(&self.search_query, _window, cx);
        self.pack_edit.sync(&self.pack_path_input, _window, cx);
        let tokens = self.ctx.tokens();
        let i18n = Arc::clone(&self.ctx.i18n);
        let rtl = i18n.is_rtl();
        let tasks = self.tasks.clone();
        let count = tasks.len();
        let selected_idx = self.selected_idx;
        let confirm_del = self.confirm_delete_id.clone();
        let tokens_copy = tokens;
        let entity = cx.entity().downgrade();
        let i18n_row = Arc::clone(&i18n);
        let statuses: [(StatusFilter, &'static str, String); 3] = [
            (StatusFilter::Open, "open", todo_text(TodoText::FilterOpen, &i18n).to_string()),
            (StatusFilter::Done, "done", i18n.tr("common.done", "Done")),
            (StatusFilter::All, "all", i18n.tr("common.all", "All")),
        ];
        let status_ok = self.status.is_ok();
        let feedback = self.feedback_text.clone();
        let acrylic = acrylic_palette(&tokens);
        let has_query = !self.search_query.trim().is_empty();
        let status_label = format_todo_status(self.status, &i18n);

        let list_area: AnyElement = if count == 0 {
            let msg = if self.gate.is_loading() {
                todo_text(TodoText::LoadingTasks, &i18n).to_string()
            } else if !status_ok {
                status_label.clone()
            } else if has_query {
                todo_text(TodoText::NoMatches, &i18n).to_string()
            } else {
                todo_text(TodoText::EmptyTasks, &i18n).to_string()
            };
            let btn: Option<AnyElement> = if self.gate.is_loading() { None }
            else if !status_ok {
                Some(coop_button("todo-empty-retry", todo_text(TodoText::Retry, &i18n), Some("refresh-cw"), ButtonKind::Secondary, &tokens)
                    .on_click(cx.listener(|this, _, _, cx| this.refresh_all(cx))).into_any_element())
            } else if has_query {
                Some(coop_button("todo-empty-clear", todo_text(TodoText::ClearFilter, &i18n), Some("act-close"), ButtonKind::Secondary, &tokens)
                    .on_click(cx.listener(|this, _, _, cx| { this.search_query.clear(); this.fetch_tasks(cx); })).into_any_element())
            } else { None };
            div().flex().flex_col().items_center().justify_center().w_full().h(px(310.0))
                .rounded(px(tokens.radius_card)).bg(acrylic.bar).gap(px(10.0))
                .child(coop_icon("tool-todo", 24.0).text_color(tokens.text_3))
                .child(div().text_ui_regular().text_color(tokens.text_2).child(msg))
                .when_some(btn, |d, el| d.child(el)).into_any_element()
        } else {
            coop_virtual_list_shell(
                "todo-virtual-list",
                count,
                320.0,
                &self.scroll_handle,
                &tokens,
                move |range, _, _| {
                    range
                        .map(|idx| {
                            render_todo_row(
                                idx,
                                &tasks[idx],
                                idx == selected_idx,
                                confirm_del.as_deref() == Some(tasks[idx].id.as_str()),
                                &i18n_row,
                                &tokens_copy,
                                entity.clone(),
                            )
                        })
                        .collect()
                },
            )
            .into_any_element()
        };

        div()
            .id("coop-todo-window")
            .track_focus(&self.focus_handle)
            .on_key_down(cx.listener(Self::handle_key_down))
            .flex()
            .flex_col()
            .size_full()
            .rounded(px(tokens.radius_window))
            .border_1()
            .border_color(acrylic.border)
            .bg(tokens.acrylic)
            .text_color(tokens.text)
            .child(
                div()
                    .flex()
                    .flex_row()
                    .items_center()
                    .justify_between()
                    .w_full()
                    .h(px(44.0))
                    .pl(px(14.))
                    .flex_shrink_0()
                    .bg(acrylic.bar)
                    .border_b_1()
                    .border_color(acrylic.divider)
                    .child(
                        div()
                            .flex_1()
                            .h_full()
                            .window_control_area(gpui_kit::WindowControlArea::Drag)
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .items_center()
                            .gap(px(8.0))
                            .child(coop_icon("square-check", 16.0).text_color(tokens.text_2))
                            .child(
                                div()
                                    .text_section_title()
                                    .text_color(tokens.text)
                                    .child(smart_view_label(self.active_view, &i18n)),
                            ),
                    )
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .items_center()
                            .gap(px(6.0))
                            .child(crate::primitives::coop_segmented_control(
                                "todo-status",
                                &statuses.each_ref().map(|s| s.2.as_str()),
                                statuses
                                    .iter()
                                    .position(|s| s.0 == self.status_filter)
                                    .unwrap_or_default(),
                                &tokens,
                                {
                                    let filters = statuses.each_ref().map(|s| s.0);
                                    cx.listener(move |this, index: &usize, _, cx| {
                                        this.status_filter = filters[*index];
                                        this.fetch_tasks(cx);
                                    })
                                },
                            ))
                            .child(
                                coop_button(
                                    "todo-refresh",
                                    i18n.tr("common.refresh", "Refresh"),
                                    Some("refresh-cw"),
                                    ButtonKind::Ghost,
                                    &tokens,
                                )
                                .on_click(cx.listener(|this, _, _, cx| this.refresh_all(cx))),
                            )
                            .child(
                                crate::views::clipboard::fields::close_button("todo-close", &tokens).on_click(cx.listener(
                                    |_, _, window, cx| {
                                        crate::views::dismiss(window, cx);
                                    },
                                )),
                            ),
                    ),
            )
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .flex_1()
                    .min_h_0()
                    .w_full()
                    .child(self.render_sidebar(&tokens, cx))
                    .child(
                        div()
                            .flex()
                            .flex_col()
                            .flex_1()
                            .min_w_0()
                            .min_h_0()
                            .p(px(14.0))
                            .gap(px(10.0))
                            .child(
                                div()
                                    .id("todo-search-box")
                                    .flex()
                                    .flex_row()
                                    .when(rtl, |d| d.flex_row_reverse())
                                    .items_center()
                                    .w_full()
                                    .h(px(34.0))
                                    .px(px(10.0))
                                    .gap(px(8.0))
                                    .rounded(px(tokens.radius_control))
                                    .bg(acrylic.bar)
                                    .border_b_1()
                                    .border_color(if self.input_target == TodoInputTarget::SearchQuery {
                                        tokens.text
                                    } else {
                                        acrylic.divider
                                    })
                                    .child(coop_icon("nav-search", 15.0).text_color(tokens.text_3))
                                    .child(div().flex_1().min_w_0().child(self.search_edit.element(&tokens))),
                            )
                            .when(self.pack_panel_open, |this| {
                                this.child(self.render_pack_panel(&tokens, cx))
                            })
                            .child(self.render_quick_add(&tokens, cx))
                            .child(list_area),
                    ),
            )
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .justify_between()
                    .w_full()
                    .h(px(30.0))
                    .px(px(14.0))
                    .gap(px(10.0))
                    .bg(acrylic.bar)
                    .border_t_1()
                    .border_color(acrylic.divider)
                    .child(if let Some(msg) = feedback {
                        div().flex().flex_row().when(rtl, |d| d.flex_row_reverse())
                            .items_center().gap(px(6.0)).px(px(8.0)).h(px(20.0))
                            .rounded(px(10.0)).bg(tokens.tile)
                            .child(div().w(px(6.0)).h(px(6.0)).rounded(px(3.0)).bg(tokens.status_green()))
                            .child(div().text_caption_regular().text_color(tokens.text).whitespace_nowrap().child(msg))
                            .into_any_element()
                    } else {
                        div().flex_1().min_w_0().truncate().text_caption_regular()
                            .when(rtl, |d| d.text_right())
                            .text_color(if status_ok { tokens.text_2 } else { tokens.text })
                            .child(status_label).into_any_element()
                    })
                    .child(coop_keycap_row(&["Tab", "Enter", "Esc"], &tokens, false)),
            )
    }
}
