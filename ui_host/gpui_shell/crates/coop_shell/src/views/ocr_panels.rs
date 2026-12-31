// Purpose: Header, left image canvas (scanline + box highlights), right pane & outbound consent modal for OcrView.
// Entry: OcrView::render_header(), render_left_canvas(), render_right_pane(), render_outbound_consent_modal().
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views/ocr_panels.rs (NU03).
// Ownership: Builds panels and source-scoped result editors owned by OcrView.
// Thread: UI-thread construction and rendering; no worker callbacks.
// Failure: Clamps overlay coordinates; never renders raw error codes or blocks the UI thread.

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    deferred, div, hsla, img, linear_color_stop, linear_gradient, px, AnyElement, ClipboardItem, Context, Hsla,
    ImgResourceLoader, InteractiveElement, IntoElement, ObjectFit, ParentElement, SharedString,
    StatefulInteractiveElement as _, Styled as _, StyledImage as _, Window,
};

use crate::assets::coop_icon;
use crate::primitives::{coop_button, measure_shortcut_button_min_width_px, ButtonKind};
use crate::theme::CoopThemeTokens;
use crate::typography::CoopTypographyExt;

use super::i18n_local::{engine_label, text, OcrStatus, OcrText};
use super::model::{
    box_colors, preview_for, project_blocks_into_stage, OcrRightTab, PendingOutboundConsent, Preview, WorkbenchLayout,
    HEADER_HEIGHT, PANE_PADDING,
};
use super::{Edit, Field, OcrInputField, OcrMenu, OcrView};

impl OcrView {
    // Each image has its own editable documents, including IME and undo state.
    pub(super) fn result_editors(
        i18n: &crate::i18n::I18nCatalog, window: &mut Window, cx: &mut Context<Self>,
    ) -> (Field, Field) {
        let markdown_edit = Field::new(
            i18n,
            |i18n| text(OcrText::MarkdownEmpty, i18n).into(),
            6,
            window,
            cx,
            |this, event, _window, _cx| match event {
                Edit::Focus => {
                    this.editors_pristine = false;
                    this.active_field = OcrInputField::MarkdownTable;
                }
                Edit::Changed(value) => {
                    this.editors_pristine = false;
                    this.markdown_text = value;
                }
                Edit::Submit => {}
            },
        );
        let text_edit = Field::new(
            i18n,
            |i18n| text(OcrText::EditableHint, i18n).into(),
            6,
            window,
            cx,
            |this, event, _window, _cx| match event {
                Edit::Focus => {
                    this.editors_pristine = false;
                    this.active_field = OcrInputField::RecognizedText;
                }
                Edit::Changed(value) => {
                    this.editors_pristine = false;
                    this.recognized_text = value;
                }
                Edit::Submit => {}
            },
        );
        (text_edit, markdown_edit)
    }

    fn header_menu(
        &self,
        menu: OcrMenu,
        compact: bool,
        tokens: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let open = self.open_menu == Some(menu);
        let angle = if open { -90.0_f32 } else { 90.0_f32 };
        let (id, label, icon, current, choices): (_, _, _, _, &[&'static str]) = match menu {
            OcrMenu::Language => (
                "ocr-language",
                OcrText::Language,
                "languages",
                self.ocr_lang,
                &["auto", "zh-CN", "en", "ja", "ko", "ru", "th", "de", "fr", "es", "ar"],
            ),
            OcrMenu::Engine => (
                "ocr-engine",
                OcrText::Engine,
                "scan-text",
                self.ocr_engine,
                &["auto", "directml", "cpu", "windows"],
            ),
            OcrMenu::Tier => (
                "ocr-tier",
                OcrText::ModelTier,
                "gauge",
                self.ocr_tier,
                &["small", "medium"],
            ),
        };
        let display = |key: &str| {
            if menu == OcrMenu::Language && key != "auto" {
                key.to_string()
            } else {
                engine_label(key, i18n)
            }
        };
        let hover = tokens.hover;
        div()
            .relative()
            .flex_shrink_0()
            .child(
                div()
                    .id(id)
                    .flex()
                    .items_center()
                    .when(rtl, |d| d.flex_row_reverse())
                    .h(px(32.0))
                    .px(px(9.0))
                    .gap(px(6.0))
                    .whitespace_nowrap()
                    .cursor_pointer()
                    .rounded(px(tokens.radius_control))
                    .border_1()
                    .border_color(if open { tokens.text_2 } else { tokens.btn_b })
                    .bg(tokens.surface)
                    .hover(move |d| d.bg(hover))
                    .when(compact, |d| d.child(coop_icon(icon, 14.0).text_color(tokens.text_2)))
                    .when(!compact, |d| {
                        d.child(
                            div()
                                .text_caption_regular()
                                .text_color(tokens.text_2)
                                .child(text(label, i18n)),
                        )
                    })
                    .child(div().text_ui_regular().text_color(tokens.text).child(display(current)))
                    .child(
                        coop_icon("act-chevron-right", 12.0)
                            .with_transformation(gpui_kit::Transformation::rotate(gpui_kit::Radians(angle.to_radians())))
                            .text_color(tokens.text_2),
                    )
                    .on_click(cx.listener(move |this, _, _, cx| {
                        this.open_menu = (!open).then_some(menu);
                        cx.stop_propagation();
                        cx.notify();
                    })),
            )
            .when(open, |trigger| {
                trigger.child(deferred(
                    div()
                        .id(SharedString::from(format!("{id}-popup")))
                        .absolute()
                        .top(px(37.0))
                        .when(rtl, |d| d.left_0())
                        .when(!rtl, |d| d.right_0())
                        .w(px(164.0))
                        .max_h(px(300.0))
                        .overflow_y_scroll()
                        .occlude()
                        .flex()
                        .flex_col()
                        .p(px(4.0))
                        .rounded(px(tokens.radius_control))
                        .border_1()
                        .border_color(tokens.line)
                        .shadow_md()
                        .bg(tokens.surface)
                        .children(choices.iter().copied().map(|value| {
                            let selected = current == value;
                            div()
                                .id(SharedString::from(format!("{id}-{value}")))
                                .flex()
                                .when(rtl, |d| d.flex_row_reverse())
                                .items_center()
                                .justify_between()
                                .h(px(32.0))
                                .px(px(8.0))
                                .rounded(px(tokens.radius_control))
                                .cursor_pointer()
                                .text_ui_regular()
                                .text_color(tokens.text)
                                .hover(move |d| d.bg(hover))
                                .child(display(value))
                                .when(selected, |d| {
                                    d.bg(tokens.tile)
                                        .child(coop_icon("act-check", 14.0).text_color(tokens.text_2))
                                })
                                .on_click(cx.listener(move |this, _, _, cx| {
                                    match menu {
                                        OcrMenu::Language => this.ocr_lang = value,
                                        OcrMenu::Engine => this.ocr_engine = value,
                                        OcrMenu::Tier => this.ocr_tier = value,
                                    }
                                    this.open_menu = None;
                                    cx.notify();
                                }))
                        })),
                ))
            })
    }

    pub(super) fn render_header(
        &self,
        tokens: &CoopThemeTokens,
        compact: bool,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();

        div()
            .flex()
            .flex_row()
            .items_center()
            .justify_between()
            .w_full()
            .flex_shrink_0()
            .h(px(HEADER_HEIGHT))
            .id("ocr-header")
            .on_click(cx.listener(|this, _, _, cx| {
                if this.open_menu.take().is_some() {
                    cx.notify();
                }
            }))
            .pl(px(14.))
            .gap(px(8.0))
            .bg(tokens.mica)
            .border_b_1()
            .border_color(tokens.line)
            .child(
                div()
                    .h_full()
                    .window_control_area(gpui_kit::WindowControlArea::Drag)
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .flex_1()
                    .min_w_0()
                    .gap(px(8.0))
                    .child(coop_icon("scan-text", 17.0).text_color(tokens.text_2))
                    .child(
                        div()
                            .min_w_0()
                            .truncate()
                            .when(rtl, |d| d.text_right())
                            .text_section_title()
                            .text_color(tokens.text)
                            .child(self.title.clone()),
                    )
                    .when(self.offline_locked_cached, |this| {
                        this.child(
                            div()
                                .flex()
                                .flex_row()
                                .items_center()
                                .when(rtl, |d| d.flex_row_reverse())
                                .flex_shrink_0()
                                .gap(px(4.0))
                                .px(px(8.0))
                                .py(px(2.0))
                                .rounded(px(tokens.radius_control))
                                .bg(tokens.tile)
                                .text_caption_regular()
                                .text_color(tokens.text)
                                .child(coop_icon("shield", 12.0).text_color(tokens.text_2))
                                .when(!compact, |d| d.child(text(OcrText::OfflineLockBadge, i18n))),
                        )
                    }),
            )
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .gap(px(4.0))
                    .flex_shrink_0()
                    .child(self.header_menu(OcrMenu::Language, compact, tokens, cx))
                    .child(self.header_menu(OcrMenu::Engine, compact, tokens, cx))
                    .child(self.header_menu(OcrMenu::Tier, compact, tokens, cx))
                    .child(
                        crate::views::clipboard::fields::close_button("ocr-close", tokens).on_click(cx.listener(
                            |this, _, window, cx| {
                                this.clear_compositions(window, cx);
                                this.prepare_close(cx);
                                crate::views::dismiss(window, cx);
                            },
                        )),
                    ),
            )
    }
}

fn document_skeleton(tokens: &CoopThemeTokens, stage_w: f32, rtl: bool) -> impl IntoElement {
    let width = (stage_w * 0.68).min(252.0);
    let ink = Hsla {
        a: if tokens.dark { 0.14 } else { 0.09 },
        ..tokens.text
    };
    let bar = |fraction, height, color: Hsla| {
        div()
            .rounded(px(4.0))
            .h(px(height))
            .w(px((width - 42.0) * fraction))
            .bg(color)
    };
    div().size_full().flex().items_center().justify_center().child(
        div()
            .flex()
            .flex_col()
            .when(rtl, |d| d.items_end())
            .w(px(width))
            .p(px(20.0))
            .gap(px(11.0))
            .rounded(px(tokens.radius_card))
            .border_1()
            .border_color(tokens.line)
            .bg(tokens.surface)
            .child(bar(
                0.52,
                10.0,
                Hsla {
                    a: 0.32,
                    ..tokens.text
                },
            ))
            .child(bar(0.78, 6.0, ink))
            .child(
                div()
                    .my(px(4.0))
                    .w_full()
                    .h(px(76.0))
                    .flex()
                    .items_center()
                    .justify_center()
                    .rounded(px(tokens.radius_control))
                    .bg(Hsla {
                        a: 0.08,
                        ..tokens.text
                    })
                    .child(coop_icon("image", 24.0).text_color(tokens.text_2)),
            )
            .children([1.0, 0.84, 0.94, 0.59].map(|w| bar(w, 6.0, ink))),
    )
}

impl OcrView {
    pub(super) fn render_left_canvas(
        &self,
        layout: &WorkbenchLayout,
        tokens: &CoopThemeTokens,
        window: &mut Window,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let (stage_w, stage_h) = layout.stage_size();
        // GPUI's img.with_loading waits 200 ms. Subscribe directly to the same
        // async asset so even the first pending frame has a document.
        let preview = preview_for(self.active_image_path.as_deref(), |path| {
            window.use_asset::<ImgResourceLoader>(&path.to_owned().into(), cx)
        });
        let failed = matches!(preview, Preview::Failed);
        if failed {
            if let Some(lease) = &self.screenshot {
                lease.release_after_decode_failure();
            }
        }
        let projected = self
            .ocr_result
            .as_ref()
            .filter(|_| !self.ocr_busy && matches!(preview, Preview::Ready(_)))
            .map_or_else(Vec::new, |res| {
                project_blocks_into_stage(&res.blocks, res.width, res.height, stage_w, stage_h)
            });
        let label = text(
            if self.ocr_result.is_some() {
                OcrText::Rescan
            } else {
                OcrText::RunRecognize
            },
            i18n,
        );
        let stage_bg = linear_gradient(
            180.0,
            linear_color_stop(tokens.stage_start, 0.0),
            linear_color_stop(tokens.stage_end, 1.0),
        );

        div()
            .flex()
            .flex_col()
            .w(px(layout.preview_width))
            .flex_shrink_0()
            .h(px(layout.pane_height))
            .p(px(PANE_PADDING))
            .gap(px(10.0))
            .rounded(px(tokens.radius_card))
            .bg(tokens.surface)
            .border_1()
            .border_color(tokens.line)
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .items_center()
                    .gap(px(6.0))
                    .child(
                        div()
                            .id("ocr-path-input")
                            .flex_1()
                            .min_w_0()
                            .h(px(32.0))
                            .px(px(8.0))
                            .flex()
                            .items_center()
                            .rounded(px(tokens.radius_control))
                            .bg(tokens.bg)
                            .child(self.path_edit.element(tokens)),
                    )
                    .child(
                        coop_button(
                            "ocr-select-region",
                            i18n.tr("coop.shell.recapture", "Capture"),
                            Some("scan-text"),
                            ButtonKind::Secondary,
                            tokens,
                        )
                        .on_click(cx.listener(|this, _, window, cx| this.select_region(window, cx))),
                    )
                    .child(if self.scan_blocked() {
                        div()
                            .flex()
                            .flex_shrink_0()
                            .items_center()
                            .justify_center()
                            .gap(px(8.0))
                            .h(px(32.0))
                            .min_w(px(measure_shortcut_button_min_width_px(label, true, &[])))
                            .rounded(px(tokens.radius_control))
                            .bg(tokens.bg)
                            .border_1()
                            .border_color(tokens.line)
                            .text_ui_regular()
                            .text_color(tokens.text_3)
                            .child(coop_icon("scan-text", 15.0).text_color(tokens.text_3))
                            .child(label)
                            .into_any_element()
                    } else {
                        coop_button("ocr-scan-btn", label, Some("scan-text"), ButtonKind::Secondary, tokens)
                            .on_click(cx.listener(|this, _, window, cx| this.start_ocr_scan(window, cx)))
                            .into_any_element()
                    })
                    // The 2 px scan indicator stays in the 10 px gap above the
                    // preview, including for edge-to-edge or transparent images.
                    .relative()
                    .when(self.ocr_busy, |row| {
                        let phase = if rtl { 1.0 - self.scan_phase } else { self.scan_phase };
                        row.child(
                            div()
                                .absolute()
                                .bottom(px(-6.0))
                                .left(px(stage_w * 0.74 * phase))
                                .w(px(stage_w * 0.26))
                                .h(px(2.0))
                                .rounded(px(1.0))
                                .bg(tokens.accent),
                        )
                    }),
            )
            .child(
                div()
                    .relative()
                    .w(px(stage_w + 2.0))
                    .h(px(stage_h + 2.0))
                    .overflow_hidden()
                    .rounded(px(tokens.radius_stage))
                    .bg(stage_bg)
                    .border_1()
                    .border_color(tokens.line)
                    .map(|stage| match preview {
                        Preview::Loading => stage.child(document_skeleton(tokens, stage_w, rtl)),
                        Preview::Ready(image) => stage.child(img(image).object_fit(ObjectFit::Contain).size_full()),
                        Preview::Empty | Preview::Failed => stage.child(
                            div()
                                .flex()
                                .flex_col()
                                .items_center()
                                .justify_center()
                                .size_full()
                                .p(px(20.0))
                                .gap(px(8.0))
                                .child(coop_icon("image", 28.0).text_color(tokens.text_3))
                                .child(
                                    div()
                                        .text_ui_regular()
                                        .text_center()
                                        .text_color(tokens.text_2)
                                        .child(text(
                                            if failed {
                                                OcrText::PreviewFailed
                                            } else {
                                                OcrText::ImagePromptTitle
                                            },
                                            i18n,
                                        )),
                                )
                                .child(
                                    div()
                                        .text_caption_regular()
                                        .text_center()
                                        .text_color(tokens.text_3)
                                        .child(text(OcrText::ImagePromptHint, i18n)),
                                )
                                .child(
                                    coop_button(
                                        "ocr-choose-image",
                                        text(OcrText::ChooseImage, i18n),
                                        Some("folder-open"),
                                        ButtonKind::Secondary,
                                        tokens,
                                    )
                                    .mt(px(6.0))
                                    .on_click(cx.listener(|this, _, window, cx| this.choose_image(window, cx))),
                                ),
                        ),
                    })
                    // Projection filters invisible blocks and caps this layer at 256 boxes.
                    .children(projected.into_iter().map(|b| {
                        let idx = b.index;
                        let selected = self.selected_block == Some(idx);
                        let (stroke, tint) = box_colors(tokens.accent, selected);
                        div()
                            .id(SharedString::from(format!("ocr-box-{idx}")))
                            .absolute()
                            .left(px(b.left))
                            .top(px(b.top))
                            .w(px(b.width))
                            .h(px(b.height))
                            .rounded(px(3.0))
                            .cursor_pointer()
                            .border_1()
                            .when(selected, |d| d.border_2())
                            .border_color(stroke)
                            .bg(tint)
                            .on_click(cx.listener(move |this, _, _, cx| {
                                this.selected_block = Some(idx);
                                this.right_tab = OcrRightTab::Text;
                                cx.notify();
                            }))
                    })),
            )
    }
}

impl OcrView {
    pub(super) fn render_right_pane(
        &self,
        layout: &WorkbenchLayout,
        tokens: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let actions = self.result_actions();
        // Keep an open editor mounted if the last character is deleted.
        let show_table = actions.copy_markdown || self.right_tab == OcrRightTab::TableMarkdown;

        let mut tabs = vec![(OcrRightTab::Text, text(OcrText::TabText, i18n))];
        if show_table {
            tabs.push((OcrRightTab::TableMarkdown, text(OcrText::TabMarkdown, i18n)));
        }
        tabs.push((OcrRightTab::Translate, text(OcrText::TabTranslate, i18n)));
        let labels = tabs.iter().map(|(_, label)| *label).collect::<Vec<_>>();
        let selected = tabs
            .iter()
            .position(|(kind, _)| *kind == self.right_tab)
            .unwrap_or_default();
        let tabs = div()
            .flex()
            .flex_col()
            .flex_shrink_0()
            .w_full()
            .min_w_0()
            .gap(px(6.))
            .child(crate::primitives::coop_segmented_control(
                "ocr-result-tabs",
                &labels,
                selected,
                tokens,
                cx.listener(move |this, index: &usize, window, cx| {
                    this.right_tab = tabs[*index].0;
                    match this.right_tab {
                        OcrRightTab::Text => {
                            this.no_text_empty = false;
                            this.text_edit.focus(window, cx);
                        }
                        OcrRightTab::TableMarkdown => this.markdown_edit.focus(window, cx),
                        OcrRightTab::Translate => {}
                    }
                    cx.notify();
                }),
            ))
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .flex_wrap()
                    .gap(px(4.))
                    .when(actions.translate_image, |d| {
                        d.child(
                            coop_button(
                                "ocr-overlay-now",
                                i18n.tr("coop.shell.translateImage", text(OcrText::OverlayTranslate, i18n)),
                                Some("image"),
                                ButtonKind::Secondary,
                                tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| this.request_translation(true, cx))),
                        )
                    })
                    .when(actions.copy_text, |d| {
                        d.child(
                            coop_button(
                                "ocr-merge",
                                i18n.tr("coop.shell.mergeLines", "Merge lines"),
                                Some("act-text"),
                                ButtonKind::Secondary,
                                tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| {
                                this.editors_pristine = false;
                                this.recognized_text =
                                    crate::views::translator::client::merge_lines_smart(&this.recognized_text);
                                cx.notify();
                            })),
                        )
                    })
                    .when(actions.copy_text, |row| {
                        row.child(
                            coop_button(
                                "ocr-copy-text",
                                text(OcrText::CopyText, i18n),
                                Some("act-copy"),
                                ButtonKind::Primary,
                                tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| this.copy_active_text(false, cx))),
                        )
                    })
                    .when(actions.copy_markdown, |this| {
                        this.child(
                            coop_button(
                                "ocr-copy-md",
                                text(OcrText::CopyMarkdown, i18n),
                                Some("act-copy"),
                                ButtonKind::Ghost,
                                tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| this.copy_active_text(true, cx))),
                        )
                    })
                    .when(actions.copy_markdown, |row| {
                        row.child(
                            coop_button(
                                "ocr-copy-table",
                                text(OcrText::CopyTableRich, i18n),
                                Some("layout-grid"),
                                ButtonKind::Secondary,
                                tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| this.copy_table(cx))),
                        )
                        .child(
                            coop_button(
                                "ocr-export-csv",
                                i18n.tr("coop.shell.exportCsv", "Export CSV"),
                                Some("folder-open"),
                                ButtonKind::Secondary,
                                tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| this.export_csv(cx))),
                        )
                    })
                    .when(
                        actions.translate_text && self.right_tab != OcrRightTab::Translate,
                        |row| {
                            row.child(
                                coop_button(
                                    "ocr-go-translate",
                                    text(OcrText::SendToTranslate, i18n),
                                    Some("languages"),
                                    ButtonKind::Secondary,
                                    tokens,
                                )
                                .on_click(cx.listener(|this, _, _, cx| this.request_translation(false, cx))),
                            )
                        },
                    ),
            );

        let missing_banner: Option<AnyElement> =
            self.ocr_result
                .as_ref()
                .filter(|r| r.status == "missing_language")
                .map(|res| {
                    let uri = res.settings.clone();
                    div()
                        .flex()
                        .flex_row()
                        .when(rtl, |d| d.flex_row_reverse())
                        .items_center()
                        .justify_between()
                        .flex_wrap()
                        .p(px(10.0))
                        .gap(px(8.0))
                        .rounded(px(tokens.radius_control))
                        .bg(tokens.tile)
                        .border_1()
                        .border_color(tokens.text_2)
                        .child(
                            div()
                                .flex_1()
                                .text_caption_regular()
                                .text_color(tokens.text)
                                .child(super::i18n_local::format_status(&OcrStatus::MissingLanguage, i18n)),
                        )
                        .child(
                            coop_button(
                                "ocr-lang-settings",
                                i18n.tr("nav.settings", "语言设置"),
                                Some("settings"),
                                ButtonKind::Secondary,
                                tokens,
                            )
                            .on_click(cx.listener(move |this, _, _, cx| this.open_lang_settings(&uri, cx))),
                        )
                        .into_any_element()
                });

        let body: AnyElement = match self.right_tab {
            OcrRightTab::Text => self.render_text_tab(tokens, cx),
            OcrRightTab::TableMarkdown => self.render_markdown_tab(tokens, cx),
            OcrRightTab::Translate => self.render_translate_tab(tokens, cx),
        };

        div()
            .flex()
            .flex_col()
            .flex_1()
            .min_w_0()
            .when(layout.stacked, |d| d.flex_none().w_full())
            .h(px(layout.pane_height))
            .p(px(PANE_PADDING))
            .gap(px(10.0))
            .rounded(px(tokens.radius_card))
            .bg(tokens.surface)
            .border_1()
            .border_color(tokens.line)
            .child(tabs)
            // A real scan is pending, including while its directory subscription is being
            // prepared. Keep the active editor mounted and the status visible in every tab.
            .when(self.ocr_busy, |pane| {
                pane.child(
                    div()
                        .id("ocr-scan-progress")
                        .flex()
                        .flex_row()
                        .when(rtl, |row| row.flex_row_reverse())
                        .items_center()
                        .flex_shrink_0()
                        .gap(px(8.0))
                        .px(px(10.0))
                        .py(px(6.0))
                        .rounded(px(tokens.radius_control))
                        .bg(tokens.tile)
                        .text_caption_regular()
                        .text_color(tokens.text_2)
                        .child(coop_icon("scan-text", 15.0).text_color(tokens.accent))
                        .child(text(OcrText::ScanningBadge, i18n)),
                )
            })
            .when_some(missing_banner, |this, el| this.child(el))
            .child(body)
            .into_any_element()
    }
}

impl OcrView {
    fn render_text_tab(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> AnyElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        if self.no_text_empty && self.recognized_text.is_empty() {
            return div()
                .flex()
                .flex_col()
                .items_center()
                .justify_center()
                .flex_1()
                .gap(px(10.0))
                .p(px(24.0))
                .rounded(px(tokens.radius_stage))
                .bg(tokens.bg)
                .border_1()
                .border_color(tokens.line)
                .child(coop_icon("scan-text", 28.0).text_color(tokens.text_3))
                .child(
                    div()
                        .text_section_title()
                        .text_center()
                        .text_color(tokens.text)
                        .child(text(OcrText::NoTextTitle, i18n)),
                )
                .child(
                    div()
                        .text_caption_regular()
                        .text_center()
                        .text_color(tokens.text_2)
                        .child(text(OcrText::NoTextHint, i18n)),
                )
                .child(
                    coop_button(
                        "ocr-empty-rescan",
                        text(OcrText::Rescan, i18n),
                        Some("refresh-cw"),
                        ButtonKind::Secondary,
                        tokens,
                    )
                    .on_click(cx.listener(|this, _, window, cx| this.start_ocr_scan(window, cx))),
                )
                .into_any_element();
        }

        let block_pills: Vec<AnyElement> = self
            .ocr_result
            .as_ref()
            .map(|r| {
                r.blocks
                    .iter()
                    .enumerate()
                    .take(24)
                    .map(|(idx, blk)| {
                        let sel = self.selected_block == Some(idx);
                        div()
                            .id(SharedString::from(format!("ocr-blk-chip-{idx}")))
                            .px(px(8.0))
                            .py(px(4.0))
                            .rounded(px(tokens.radius_control))
                            .cursor_pointer()
                            .bg(if sel { tokens.tile } else { tokens.bg })
                            .border_1()
                            .border_color(if sel { tokens.text_2 } else { tokens.line })
                            .text_caption_regular()
                            .text_color(if sel { tokens.text } else { tokens.text_2 })
                            .child(blk.text.clone())
                            .on_click(cx.listener(move |this, _, _, cx| {
                                this.selected_block = Some(idx);
                                cx.notify();
                            }))
                            .into_any_element()
                    })
                    .collect()
            })
            .unwrap_or_default();

        div()
            .flex()
            .flex_col()
            .flex_1()
            .min_h_0()
            .gap(px(8.0))
            .when(!block_pills.is_empty(), |this| {
                this.child(
                    div()
                        .flex()
                        .flex_row()
                        .when(rtl, |d| d.flex_row_reverse())
                        .flex_wrap()
                        .gap(px(4.0))
                        .id("ocr-block-list")
                        .max_h(px(88.0))
                        .overflow_y_scroll()
                        .children(block_pills),
                )
            })
            .child(
                div()
                    .id("ocr-text-editor")
                    .flex()
                    .flex_col()
                    .flex_1()
                    .min_h_0()
                    .p(px(12.0))
                    .gap(px(6.0))
                    .rounded(px(tokens.radius_stage))
                    .bg(tokens.bg)
                    .child(self.text_edit.element(tokens)),
            )
            .into_any_element()
    }

    fn render_markdown_tab(&self, tokens: &CoopThemeTokens, _cx: &mut Context<Self>) -> AnyElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        div()
            .flex()
            .flex_col()
            .flex_1()
            .min_h_0()
            .gap(px(8.0))
            .when(!self.markdown_text.trim().is_empty(), |d| {
                d.child(
                    div()
                        .flex()
                        .flex_row()
                        .when(rtl, |r| r.flex_row_reverse())
                        .items_center()
                        .gap(px(6.0))
                        .px(px(10.0))
                        .py(px(6.0))
                        .rounded(px(tokens.radius_control))
                        .bg(tokens.tile)
                        .child(coop_icon("layout-grid", 14.0).text_color(tokens.text_2))
                        .child(
                            div()
                                .flex_1()
                                .text_caption_regular()
                                .when(rtl, |t| t.text_right())
                                .text_color(tokens.text_2)
                                .child(text(OcrText::TableCopyGuide, i18n)),
                        ),
                )
            })
            .child(
                div()
                    .id("ocr-md-editor")
                    .flex()
                    .flex_col()
                    .flex_1()
                    .min_h_0()
                    .p(px(12.0))
                    .rounded(px(tokens.radius_stage))
                    .bg(tokens.bg)
                    .child(self.markdown_edit.element(tokens)),
            )
            .into_any_element()
    }
}

impl OcrView {
    fn render_translate_tab(&self, tokens: &CoopThemeTokens, cx: &mut Context<Self>) -> AnyElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let locked = self.offline_locked();
        let actions = self.result_actions();
        let targets: [&'static str; 10] = [
            "zh-CN", "zh-TW", "en", "ja", "ko", "ru", "es", "de", "fr", "ar",
        ];

        let cards: Vec<AnyElement> = self
            .translate_result
            .as_ref()
            .map(|res| {
                res.translations
                    .iter()
                    .enumerate()
                    .map(|(i, item)| {
                        let is_sel = !res.selected.is_empty() && res.selected == item.engine;
                        let joined = item.lines.join("\n");
                        let copy_val = joined.clone();
                        div()
                            .flex()
                            .flex_col()
                            .flex_shrink_0()
                            .p(px(10.0))
                            .gap(px(4.0))
                            .rounded(px(tokens.radius_stage))
                            .bg(if is_sel { tokens.tile } else { tokens.hover })
                            .child(
                                div()
                                    .flex()
                                    .flex_row()
                                    .when(rtl, |d| d.flex_row_reverse())
                                    .items_center()
                                    .justify_between()
                                    .child(
                                        div()
                                            .text_section_title()
                                            .text_color(tokens.text)
                                            .child(engine_label(&item.engine, i18n)),
                                    )
                                    .when(!joined.trim().is_empty(), |this| {
                                        this.child(
                                            coop_button(
                                                SharedString::from(format!("ocr-tr-copy-{i}")),
                                                i18n.tr("common.copy", "复制"),
                                                Some("act-copy"),
                                                ButtonKind::Ghost,
                                                tokens,
                                            )
                                            .on_click(cx.listener(
                                                move |this, _, _, cx| {
                                                    cx.write_to_clipboard(ClipboardItem::new_string(copy_val.clone()));
                                                    this.status = OcrStatus::CopiedText;
                                                    cx.notify();
                                                },
                                            )),
                                        )
                                    }),
                            )
                            .child(
                                div()
                                    .w_full()
                                    .text_ui_regular()
                                    .when(rtl, |d| d.text_right())
                                    .text_color(if item.error.is_empty() {
                                        tokens.text
                                    } else {
                                        tokens.accent
                                    })
                                    .child(if item.error.is_empty() {
                                        joined
                                    } else {
                                        crate::views::translator::i18n_local::friendly_engine_error(&item.error, i18n)
                                            .to_string()
                                    }),
                            )
                            .into_any_element()
                    })
                    .collect()
            })
            .unwrap_or_default();

        div()
            .id("ocr-tr-cards")
            .flex()
            .flex_col()
            .flex_1()
            .min_w_0()
            .min_h_0()
            .overflow_y_scroll()
            .gap(px(8.0))
            .when(self.is_engine_enabled("glossary"), |d| {
                d.child(
                    div()
                        .h(px(68.))
                        .flex_shrink_0()
                        .bg(tokens.hover)
                        .rounded(px(tokens.radius_control))
                        .child(self.glossary_edit.element(tokens)),
                )
            })
            .child(
                div()
                    .flex()
                    .flex_col()
                    .flex_shrink_0()
                    .gap(px(6.0))
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .flex_wrap()
                            .gap(px(4.0))
                            .children(crate::views::translator::client::ALL_TRANSLATE_ENGINES.into_iter().map(|eng| {
                                let is_online = crate::views::translator::client::is_online_engine(eng);
                                let active = self.is_engine_enabled(eng) && (!locked || !is_online);
                                coop_button(
                                    SharedString::from(format!("ocr-eng-{eng}")),
                                    engine_label(eng, i18n),
                                    (eng == "glossary").then_some("shield"),
                                    if active { ButtonKind::Secondary } else { ButtonKind::Ghost },
                                    tokens,
                                )
                                .on_click(cx.listener(move |this, _, _, cx| this.toggle_engine(eng, cx)))
                            })),
                    )
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .flex_wrap()
                            .gap(px(4.0))
                            .children(targets.into_iter().map(|lang| {
                                let active = self.target_lang == lang;
                                coop_button(
                                    SharedString::from(format!("ocr-target-{lang}")),
                                    lang,
                                    None,
                                    if active { ButtonKind::Secondary } else { ButtonKind::Ghost },
                                    tokens,
                                )
                                .on_click(cx.listener(move |this, _, _, cx| {
                                    this.target_lang = lang;
                                    cx.notify();
                                }))
                            })),
                    ),
            )
            .child(
                div()
                    .flex()
                    .flex_row()
                    .when(rtl, |d| d.flex_row_reverse())
                    .flex_wrap()
                    .flex_shrink_0()
                    .gap(px(6.0))
                    .when(actions.translate_text, |row| {
                        row.child(
                            coop_button(
                                "ocr-run-translate",
                                text(OcrText::SendToTranslate, i18n),
                                Some("languages"),
                                ButtonKind::Secondary,
                                tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| this.request_translation(false, cx))),
                        )
                    })
                    .when(self.overlay_image_path.is_some(), |row| {
                        row.child(
                            coop_button(
                                "ocr-pin-translation",
                                if i18n.code().starts_with("zh") {
                                    "再次贴出译图"
                                } else {
                                    "Pin again"
                                },
                                Some("tool-pin"),
                                ButtonKind::Secondary,
                                tokens,
                            )
                            .on_click(cx.listener(|this, _, _, cx| this.pin_translation(cx))),
                        )
                    }),
            )
            .when_some(self.overlay_image_path.clone(), |this, overlay| {
                this.child(
                    img(overlay)
                        .object_fit(ObjectFit::Contain)
                        .w_full()
                        .flex_shrink_0()
                        .h(px(160.0))
                        .rounded(px(tokens.radius_stage)),
                )
            })
            .children(cards)
            .into_any_element()
    }
}

impl OcrView {
    pub(super) fn render_outbound_consent_modal(
        &self,
        pending: &PendingOutboundConsent,
        tokens: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> AnyElement {
        let i18n = &self.ctx.i18n;
        let rtl = i18n.is_rtl();
        let providers: String = pending
            .engines
            .iter()
            .filter(|&&e| e != "glossary")
            .map(|&e| engine_label(e, i18n))
            .collect::<Vec<_>>()
            .join(" / ");

        div()
            .id("ocr-outbound-modal-scrim")
            .occlude()
            .absolute()
            .inset_0()
            .flex()
            .items_center()
            .justify_center()
            .bg(hsla(0.0, 0.0, 0.0, if tokens.dark { 0.56 } else { 0.36 }))
            .child(
                div()
                    .flex()
                    .flex_col()
                    .w(px(440.0))
                    .p(px(18.0))
                    .gap(px(12.0))
                    .rounded(px(tokens.radius_card))
                    .bg(tokens.surface)
                    .border_1()
                    .border_color(tokens.text_2)
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .items_center()
                            .gap(px(8.0))
                            .child(coop_icon("shield", 18.0).text_color(tokens.text_2))
                            .child(
                                div()
                                    .text_card_title()
                                    .text_color(tokens.text)
                                    .child(text(OcrText::ConfirmOutboundTitle, i18n)),
                            ),
                    )
                    .child(
                        div()
                            .text_caption_regular()
                            .when(rtl, |d| d.text_right())
                            .text_color(tokens.text_2)
                            .child(text(OcrText::ConfirmOutboundBody, i18n)),
                    )
                    .child(
                        div()
                            .flex()
                            .flex_col()
                            .p(px(10.0))
                            .gap(px(4.0))
                            .rounded(px(tokens.radius_control))
                            .bg(tokens.bg)
                            .border_1()
                            .border_color(tokens.line)
                            .child(
                                div()
                                    .text_caption_regular()
                                    .when(rtl, |d| d.text_right())
                                    .text_color(tokens.text_2)
                                    .child(format!(
                                        "{}: {} · {}: {}",
                                        text(OcrText::ProviderLabel, i18n),
                                        providers,
                                        text(OcrText::TargetLangLabel, i18n),
                                        pending.target_lang
                                    )),
                            )
                            .child(
                                div()
                                    .text_caption_regular()
                                    .when(rtl, |d| d.text_right())
                                    .text_color(tokens.text)
                                    .child(format!("{}: {}", text(OcrText::PreviewLabel, i18n), pending.preview)),
                            ),
                    )
                    .child(
                        div()
                            .flex()
                            .flex_row()
                            .when(rtl, |d| d.flex_row_reverse())
                            .justify_end()
                            .flex_wrap()
                            .gap(px(8.0))
                            .child(
                                coop_button(
                                    "ocr-consent-cancel",
                                    i18n.tr("common.cancel", "取消"),
                                    Some("act-close"),
                                    ButtonKind::Secondary,
                                    tokens,
                                )
                                .on_click(cx.listener(|this, _, _, cx| this.cancel_pending_outbound(cx))),
                            )
                            .child(
                                coop_button(
                                    "ocr-consent-send",
                                    text(OcrText::ConfirmOutboundSend, i18n),
                                    Some("languages"),
                                    ButtonKind::Secondary,
                                    tokens,
                                )
                                .on_click(cx.listener(|this, _, _, cx| this.confirm_pending_outbound(cx))),
                            ),
                    ),
            )
            .into_any_element()
    }
}
