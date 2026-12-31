// Purpose: Render a task row and its inline completion, selection and deletion confirmation controls.
// Entry: render_todo_row.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/todo_render.rs (N-05 WRITE_LOCK).
// Ownership: Renders a task snapshot; mutations and selection remain owned by TodoWindowView.
// Thread: GPUI window render and input callbacks; IPC remains in the owner.
// Failure: No fake tasks or direct persistence; forwards only the owner's validated actions.

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, px, AnyElement, InteractiveElement, IntoElement, ParentElement, SharedString,
    StatefulInteractiveElement as _, Styled as _,
};

use crate::primitives::{coop_button, ButtonKind};
use crate::theme::CoopThemeTokens;
use crate::typography::CoopTypographyExt;

use super::client::{acrylic_palette, TodoDeleteClick, TodoSmartView, TodoTaskItem};
use super::i18n_local::{smart_view_label, text as todo_text, TodoStatus, TodoText};
use super::TodoWindowView;

pub(super) fn render_todo_row(
    idx: usize,
    task: &TodoTaskItem,
    selected: bool,
    confirming_delete: bool,
    confirm_revision: u64,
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
                this.select_task_row(idx);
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
                                if this.delete_confirmation.revision() != confirm_revision {
                                    return;
                                }
                                let cancelled = this.delete_confirmation.cancel();
                                this.restore_status_after_cancel(cancelled);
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
                    .on_click(move |ev, _, cx| {
                        let id = task_id_del.clone();
                        let clicks = ev.click_count();
                        let _ = e_del.update(cx, |this, cx| {
                            match this.delete_confirmation.click(&id, confirming_delete, confirm_revision, clicks) {
                                TodoDeleteClick::Submit => this.delete_task(id, cx),
                                TodoDeleteClick::Arm => {
                                    this.set_status(TodoStatus::ConfirmDelete);
                                    cx.notify();
                                }
                                TodoDeleteClick::Ignore => {}
                            }
                        });
                    }),
                ),
        )
        .into_any_element()
}
