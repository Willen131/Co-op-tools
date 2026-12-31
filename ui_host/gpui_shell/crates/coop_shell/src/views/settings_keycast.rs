// Purpose: WYSIWYG Keycast settings panel with live preview, screen drag, sliders, and 16-locale copy.
// Entry: CoopShellView::keycast_controls(), KeycastUiState, slider drag handlers.
// Scope: Shared by Settings page and Presentation module page (4 themes + Arabic RTL).
// Ownership: CoopShellView owns SettingsSnapshot, KeycastUiState, and reposition toggle state.
// Thread: GPUI UI thread only; Kernel.v1 ToolId::Keycast (17) commands run on IPC worker.
// Failure: Clamps all numeric inputs safely; reports explicit preview/reposition IPC failures.

use std::cell::Cell;
use std::rc::Rc;
use std::time::{Duration, Instant};

use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    canvas, div, fill, hsla, point, px, size, Bounds, BoxShadow, Context, Div, InteractiveElement,
    IntoElement, MouseButton, MouseDownEvent, MouseMoveEvent, ParentElement, Pixels, SharedString,
    StatefulInteractiveElement as _, Styled as _,
};

use crate::kernel_ipc::KernelCommand;
use crate::primitives::{coop_button, coop_keycap_row, coop_switch, ButtonKind};
use crate::settings_store::{
    clamp_keycast_pct, normalize_keycast_filter_mode, normalize_keycast_position, SettingsSnapshot,
    DEFAULT_KEYCAST_CUSTOM_X, DEFAULT_KEYCAST_CUSTOM_Y,
};
use crate::shell_view::CoopShellView;
use crate::theme::CoopThemeTokens;
use crate::typography::{cached_mono_font, tabular_num_features, CoopTypographyExt};

const KEYCAST_TOOL_ID: u16 = 17;
const LIVE_DRAG_INTERVAL: Duration = Duration::from_millis(40);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum KeycastSliderKind {
    CustomX = 0,
    CustomY = 1,
    FontSize = 2,
    Opacity = 3,
    Duration = 4,
    MergeTimeout = 5,
}

pub(crate) struct KeycastUiState {
    pub(crate) active_slider: Option<KeycastSliderKind>,
    pub(crate) track_bounds: [Rc<Cell<Option<Bounds<Pixels>>>>; 6],
    pub(crate) last_live_send: Option<Instant>,
}

impl Default for KeycastUiState {
    fn default() -> Self {
        Self {
            active_slider: None,
            track_bounds: std::array::from_fn(|_| Rc::new(Cell::new(None))),
            last_live_send: None,
        }
    }
}

impl KeycastUiState {
    pub(crate) fn is_dragging(&self) -> bool {
        self.active_slider.is_some()
    }
}

fn keycast_locale_idx(code: &str) -> usize {
    match code {
        "zh" => 0, "zh-TW" => 1, "en" => 2, "ja" => 3,
        "ko" => 4, "de" => 5, "fr" => 6, "es" => 7,
        "it" => 8, "pt-BR" => 9, "ru" => 10, "pl" => 11,
        "tr" => 12, "vi" => 13, "id" => 14, "ar" => 15,
        _ => 2,
    }
}

fn offline_pick(code: &str, row: [&'static str; 16]) -> &'static str {
    row[keycast_locale_idx(code)]
}

#[derive(Clone, Copy)]
enum KeycastCopy {
    RepositionStart,
    RepositionLock,
    RepositionHint,
    CustomPosTitle,
    CustomPosDesc,
    AxisX,
    AxisY,
    SizeSmall,
    SizeStandard,
    SizeLarge,
    SizeXLarge,
}

fn keycast_copy(code: &str, key: KeycastCopy) -> &'static str {
    match key {
        KeycastCopy::RepositionStart => offline_pick(code, [
            "在屏幕上拖动调整位置", "在螢幕上拖曳調整位置", "Drag on Screen to Position", "画面上でドラッグして配置",
            "화면에서 드래그해 위치 조정", "Auf Bildschirm frei verschieben", "Déplacer sur l'écran", "Arrastrar en pantalla",
            "Trascina sullo schermo", "Arrastar na tela", "Перетащить на экране", "Przeciągnij na ekranie",
            "Ekranda sürükleyerek konumla", "Kéo trên màn hình để đặt vị trí", "Seret di layar untuk memposisikan", "اسحب على الشاشة لتحديد الموضع",
        ]),
        KeycastCopy::RepositionLock => offline_pick(code, [
            "完成并锁定位置", "完成並鎖定位置", "Done & Lock Position", "位置を確定してロック",
            "완료 및 위치 잠금", "Fertig & Position sperren", "Terminer et verrouiller", "Listo y bloquear posición",
            "Fine e blocca posizione", "Concluir e bloquear posição", "Готово и закрепить", "Gotowe i zablokuj pozycję",
            "Tamamla ve konumu kilitle", "Xong & khóa vị trí", "Selesai & kunci posisi", "تم وقفل الموضع",
        ]),
        KeycastCopy::RepositionHint => offline_pick(code, [
            "拖动屏幕上的按键胶囊调整坐标，滚动鼠标滚轮可实时缩放字号。",
            "拖曳螢幕上的按鍵膠囊調整座標，滾動滑鼠滾輪可即時縮放字號。",
            "Drag the on-screen keycap capsule to position it; scroll wheel resizes font live.",
            "画面上のキーカプセルをドラッグして配置し、ホイールで文字サイズを調整します。",
            "화면의 키 캡슐을 드래그해 배치하고 마우스 휠로 글꼴 크기를 실시간 조절하세요.",
            "Ziehen Sie die Tastenkapsel auf dem Bildschirm; das Mausrad skaliert die Schrift live.",
            "Glissez la capsule sur l'écran pour la placer ; la molette ajuste la taille en direct.",
            "Arrastra la cápsula en pantalla para ubicarla; la rueda ajusta el tamaño en vivo.",
            "Trascina la capsula sullo schermo per posizionarla; la rotellina ridimensiona il testo.",
            "Arraste a cápsula na tela para posicionar; a roda do mouse ajusta o tamanho ao vivo.",
            "Перетащите капсулу на экране для размещения; колесо мыши меняет размер шрифта.",
            "Przeciągnij kapsułę na ekranie, aby ją ustawić; kółko myszy zmienia rozmiar czcionki.",
            "Tuş kapsülünü ekranda sürükleyerek konumlandırın; tekerlek yazı boyutunu ayarlar.",
            "Kéo viên phím trên màn hình để đặt vị trí; cuộn chuột để đổi cỡ chữ trực tiếp.",
            "Seret kapsul tombol di layar untuk memposisikan; roda gulir mengubah ukuran huruf.",
            "اسحب كبسولة المفاتيح على الشاشة لتحديد الموضع، واستخدم عجلة الفأرة لتغيير الحجم مباشرة.",
        ]),
        KeycastCopy::CustomPosTitle => offline_pick(code, [
            "自定义自由位置", "自訂自由位置", "Custom Free Position", "カスタム自由位置",
            "사용자 지정 자유 위치", "Benutzerdefinierte Position", "Position libre personnalisée", "Posición libre personalizada",
            "Posizione libera personalizzata", "Posição livre personalizada", "Произвольная позиция", "Dowolna pozycja",
            "Özel serbest konum", "Vị trí tự do tùy chỉnh", "Posisi Bebas Kustom", "موضع حر مخصص",
        ]),
        KeycastCopy::CustomPosDesc => offline_pick(code, [
            "拖动下方 X/Y 滑块或启用屏幕拖动，将按键胶囊放置到任意坐标。",
            "拖曳下方 X/Y 滑桿或啟用螢幕拖曳，將按鍵膠囊放置到任意座標。",
            "Drag X/Y sliders below or use screen drag to place the capsule anywhere.",
            "下の X/Y スライダーまたは画面ドラッグで任意の座標に配置します。",
            "아래 X/Y 슬라이더나 화면 드래그로 캡슐을 원하는 좌표에 배치합니다.",
            "Verschieben Sie X/Y-Regler unten oder direkt auf dem Bildschirm.",
            "Utilisez les curseurs X/Y ou le glisser à l'écran pour placer la capsule.",
            "Usa los controles X/Y o arrastra en pantalla para colocar la cápsula.",
            "Usa i cursori X/Y o trascina sullo schermo per posizionare la capsula.",
            "Use os controles X/Y ou arraste na tela para posicionar a cápsula.",
            "Настройте ползунки X/Y ниже или перетащите капсулу прямо на экране.",
            "Użyj suwaków X/Y poniżej lub przeciągnij kapsułę bezpośrednio na ekranie.",
            "Kapsülü istediğiniz yere koymak için X/Y kaydırıcılarını veya ekran sürüklemeyi kullanın.",
            "Kéo thanh trượt X/Y bên dưới hoặc kéo trên màn hình để đặt ở bất kỳ đâu.",
            "Geser kontrol X/Y di bawah atau seret di layar untuk menempatkan kapsul.",
            "اسحب منزلقات X/Y أدناه أو استخدم السحب على الشاشة لوضع الكبسولة في أي مكان.",
        ]),
        KeycastCopy::AxisX => offline_pick(code, [
            "水平位置 X", "水平位置 X", "Horizontal X", "水平位置 X",
            "가로 위치 X", "Horizontal X", "Position X", "Horizontal X",
            "Orizzontale X", "Horizontal X", "По горизонтали X", "Poziomo X",
            "Yatay X", "Vị trí ngang X", "Horizontal X", "الموضع الأفقي X",
        ]),
        KeycastCopy::AxisY => offline_pick(code, [
            "垂直位置 Y", "垂直位置 Y", "Vertical Y", "垂直位置 Y",
            "세로 위치 Y", "Vertikal Y", "Position Y", "Vertical Y",
            "Verticale Y", "Vertical Y", "По вертикали Y", "Pionowo Y",
            "Dikey Y", "Vị trí dọc Y", "Vertikal Y", "الموضع الرأسي Y",
        ]),
        KeycastCopy::SizeSmall => offline_pick(code, [
            "小", "小", "Small", "小", "작게", "Klein", "Petit", "Pequeño",
            "Piccolo", "Pequeno", "Малый", "Mały", "Küçük", "Nhỏ", "Kecil", "صغير",
        ]),
        KeycastCopy::SizeStandard => offline_pick(code, [
            "标准", "標準", "Standard", "標準", "표준", "Standard", "Standard", "Estándar",
            "Standard", "Padrão", "Стандарт", "Standard", "Standart", "Chuẩn", "Standar", "قياسي",
        ]),
        KeycastCopy::SizeLarge => offline_pick(code, [
            "大", "大", "Large", "大", "크게", "Groß", "Grand", "Grande",
            "Grande", "Grande", "Крупный", "Duży", "Büyük", "Lớn", "Besar", "كبير",
        ]),
        KeycastCopy::SizeXLarge => offline_pick(code, [
            "特大", "特大", "XL", "特大", "특대", "Sehr groß", "Très grand", "Muy grande",
            "Molto grande", "Extra grande", "Очень крупный", "Bardzo duży", "Çok büyük", "Rất lớn", "Sangat besar", "كبير جداً",
        ]),
    }
}

fn ratio_from_x(bounds: Bounds<Pixels>, cursor_x: Pixels) -> f32 {
    let pad = 8.0_f32;
    let usable = (f32::from(bounds.size.width) - pad * 2.0).max(1.0);
    let rel = f32::from(cursor_x - bounds.left()) - pad;
    (rel / usable).clamp(0.0, 1.0)
}

fn slider_ratio_for(s: &SettingsSnapshot, kind: KeycastSliderKind) -> f32 {
    match kind {
        KeycastSliderKind::CustomX => (s.keycast_custom_x / 100.0).clamp(0.0, 1.0),
        KeycastSliderKind::CustomY => (s.keycast_custom_y / 100.0).clamp(0.0, 1.0),
        KeycastSliderKind::FontSize => ((s.keycast_font_size as f32 - 14.0) / 50.0).clamp(0.0, 1.0),
        KeycastSliderKind::Opacity => ((s.keycast_opacity as f32 - 20.0) / 80.0).clamp(0.0, 1.0),
        KeycastSliderKind::Duration => ((s.keycast_duration as f32 - 600.0) / 9400.0).clamp(0.0, 1.0),
        KeycastSliderKind::MergeTimeout => {
            ((s.keycast_merge_timeout as f32 - 200.0) / 4800.0).clamp(0.0, 1.0)
        }
    }
}

fn apply_slider_ratio(s: &mut SettingsSnapshot, kind: KeycastSliderKind, ratio: f32) -> bool {
    let r = ratio.clamp(0.0, 1.0);
    match kind {
        KeycastSliderKind::CustomX => {
            let next = clamp_keycast_pct(r * 100.0, DEFAULT_KEYCAST_CUSTOM_X);
            let changed = (s.keycast_custom_x - next).abs() > 0.01 || s.keycast_position != "custom";
            s.keycast_custom_x = next; s.keycast_position = "custom".to_string(); changed
        }
        KeycastSliderKind::CustomY => {
            let next = clamp_keycast_pct(r * 100.0, DEFAULT_KEYCAST_CUSTOM_Y);
            let changed = (s.keycast_custom_y - next).abs() > 0.01 || s.keycast_position != "custom";
            s.keycast_custom_y = next; s.keycast_position = "custom".to_string(); changed
        }
        KeycastSliderKind::FontSize => {
            let next = (14 + (r * 50.0).round() as i32).clamp(14, 64) as u32;
            let changed = s.keycast_font_size != next; s.keycast_font_size = next; changed
        }
        KeycastSliderKind::Opacity => {
            let next = (20 + (r * 80.0).round() as i32).clamp(20, 100) as u32;
            let changed = s.keycast_opacity != next; s.keycast_opacity = next; changed
        }
        KeycastSliderKind::Duration => {
            let next = (600 + ((r * 94.0).round() as i32) * 100).clamp(600, 10000) as u32;
            let changed = s.keycast_duration != next; s.keycast_duration = next; changed
        }
        KeycastSliderKind::MergeTimeout => {
            let next = (200 + ((r * 96.0).round() as i32) * 50).clamp(200, 5000) as u32;
            let changed = s.keycast_merge_timeout != next; s.keycast_merge_timeout = next; changed
        }
    }
}

impl CoopShellView {
    pub(crate) fn submit_keycast_payload(&mut self, payload: impl Into<String>, report_error: bool, cx: &mut Context<Self>) {
        let req = self.ipc.submit(KernelCommand::Summon { tool_id: KEYCAST_TOOL_ID, payload: payload.into() });
        if report_error {
            cx.spawn(async move |this, cx| {
                let outcome = req.await;
                if !outcome.is_ok() {
                    let _ = this.update(cx, |this, cx| { this.record_ipc_outcome(outcome); cx.notify(); });
                }
            })
            .detach();
        }
    }

    fn send_live_slider_ipc(&mut self, kind: KeycastSliderKind, cx: &mut Context<Self>) {
        let cmd = match kind {
            KeycastSliderKind::CustomX | KeycastSliderKind::CustomY => {
                self.submit_keycast_payload("pos custom", false, cx);
                format!("custom_pos {:.1} {:.1}", self.settings.keycast_custom_x, self.settings.keycast_custom_y)
            }
            KeycastSliderKind::FontSize => format!("font {}", self.settings.keycast_font_size),
            KeycastSliderKind::Opacity => format!("opacity {}", self.settings.keycast_opacity),
            KeycastSliderKind::Duration => format!("duration {}", self.settings.keycast_duration),
            KeycastSliderKind::MergeTimeout => format!("merge_timeout {}", self.settings.keycast_merge_timeout),
        };
        self.submit_keycast_payload(cmd, false, cx);
        self.submit_keycast_payload("preview", false, cx);
    }

    fn begin_keycast_slider_drag(
        &mut self,
        kind: KeycastSliderKind,
        cursor_x: Pixels,
        cx: &mut Context<Self>,
    ) {
        self.page_state.keycast.active_slider = Some(kind);
        if let Some(bounds) = self.page_state.keycast.track_bounds[kind as usize].get() {
            let ratio = ratio_from_x(bounds, cursor_x);
            if apply_slider_ratio(&mut self.settings, kind, ratio) {
                self.page_state.keycast.last_live_send = Some(Instant::now());
                self.send_live_slider_ipc(kind, cx);
            }
        }
        cx.notify();
    }

    pub(crate) fn update_keycast_slider_drag(
        &mut self,
        ev: &MouseMoveEvent,
        cx: &mut Context<Self>,
    ) {
        let Some(kind) = self.page_state.keycast.active_slider else {
            return;
        };
        if ev.pressed_button != Some(MouseButton::Left) {
            self.finish_keycast_slider_drag(cx);
            return;
        }
        if let Some(bounds) = self.page_state.keycast.track_bounds[kind as usize].get() {
            let ratio = ratio_from_x(bounds, ev.position.x);
            if apply_slider_ratio(&mut self.settings, kind, ratio) {
                let due = self
                    .page_state
                    .keycast
                    .last_live_send
                    .is_none_or(|last| last.elapsed() >= LIVE_DRAG_INTERVAL);
                if due {
                    self.page_state.keycast.last_live_send = Some(Instant::now());
                    self.send_live_slider_ipc(kind, cx);
                }
                cx.notify();
            }
        }
    }

    pub(crate) fn finish_keycast_slider_drag(&mut self, cx: &mut Context<Self>) {
        let Some(kind) = self.page_state.keycast.active_slider.take() else {
            return;
        };
        self.page_state.keycast.last_live_send = None;
        self.persist_edit(cx, |_| {});
        self.send_live_slider_ipc(kind, cx);
    }

    fn toggle_keycast_reposition(&mut self, cx: &mut Context<Self>) {
        let next = !self.keycast_reposition_active;
        self.keycast_reposition_active = next;
        if next {
            if normalize_keycast_position(&self.settings.keycast_position) != "custom" {
                self.persist_edit(cx, |s| s.keycast_position = "custom".to_string());
            }
            self.submit_keycast_payload("reposition on", true, cx);
        } else {
            self.submit_keycast_payload("reposition off", true, cx);
        }
        cx.notify();
    }

    fn reset_keycast_defaults(&mut self, cx: &mut Context<Self>) {
        if self.keycast_reposition_active {
            self.keycast_reposition_active = false;
            self.submit_keycast_payload("reposition off", false, cx);
        }
        let d = SettingsSnapshot::default();
        self.persist_edit(cx, |s| {
            s.keycast_position.clone_from(&d.keycast_position);
            s.keycast_custom_x = d.keycast_custom_x;
            s.keycast_custom_y = d.keycast_custom_y;
            s.keycast_font_size = d.keycast_font_size;
            s.keycast_opacity = d.keycast_opacity;
            s.keycast_filter_mode.clone_from(&d.keycast_filter_mode);
            s.keycast_duration = d.keycast_duration;
            s.keycast_merge_keys = d.keycast_merge_keys;
            s.keycast_merge_timeout = d.keycast_merge_timeout;
            s.keycast_bypass_fullscreen = d.keycast_bypass_fullscreen;
        });
        self.submit_keycast_payload("preview", false, cx);
    }

    fn render_keycast_slider_track(
        &self,
        id: &'static str,
        kind: KeycastSliderKind,
        t: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl IntoElement {
        let ratio = slider_ratio_for(&self.settings, kind);
        let dragging = self.page_state.keycast.active_slider == Some(kind);
        let bounds_slot = self.page_state.keycast.track_bounds[kind as usize].clone();
        let track_bg = if t.dark { hsla(0., 0., 1., 0.15) } else { hsla(0., 0., 0., 0.11) };
        let (fill_col, thumb_bg, thumb_border) =
            (t.accent, t.surface, if dragging { t.accent } else { t.btn_b });
        let thumb_shadow = BoxShadow {
            color: hsla(0., 0., 0., if t.dark { 0.36 } else { 0.16 }),
            offset: point(px(0.), px(1.)), blur_radius: px(2.5), spread_radius: px(0.), inset: false,
        };
        div()
            .id(id).relative().flex_1().min_w(px(120.)).h(px(26.)).cursor_pointer()
            .on_mouse_down(MouseButton::Left, cx.listener(move |this, ev: &MouseDownEvent, _, cx| {
                cx.stop_propagation();
                this.begin_keycast_slider_drag(kind, ev.position.x, cx);
            }))
            .child(
                canvas(
                    move |bounds, _, _| bounds_slot.set(Some(bounds)),
                    move |bounds, _, window, _| {
                        let pad = 8.0;
                        let usable = (f32::from(bounds.size.width).max(1.0) - pad * 2.0).max(1.0);
                        let h = f32::from(bounds.size.height);
                        let track_y = bounds.top() + px((h - 4.0) * 0.5);
                        let track_rect = Bounds::new(point(bounds.left() + px(pad), track_y), size(px(usable), px(4.0)));
                        window.paint_quad(fill(track_rect, track_bg).corner_radii(px(2.0)));
                        let fill_w = (usable * ratio).max(0.0);
                        if fill_w > 0.5 {
                            let fill_rect = Bounds::new(point(bounds.left() + px(pad), track_y), size(px(fill_w), px(4.0)));
                            window.paint_quad(fill(fill_rect, fill_col).corner_radii(px(2.0)));
                        }
                        let thumb_d = if dragging { 16.0 } else { 14.0 };
                        let (cx_pos, cy_pos) = (bounds.left() + px(pad + fill_w), bounds.top() + px(h * 0.5));
                        let thumb_rect = Bounds::new(point(cx_pos - px(thumb_d * 0.5), cy_pos - px(thumb_d * 0.5)), size(px(thumb_d), px(thumb_d)));
                        let radius = px(thumb_d * 0.5);
                        window.paint_drop_shadows(thumb_rect, radius.into(), &[thumb_shadow]);
                        window.paint_quad(
                            fill(thumb_rect, thumb_bg).corner_radii(radius)
                                .border_widths(px(if dragging { 2.0 } else { 1.25 })).border_color(thumb_border),
                        );
                    },
                )
                .size_full(),
            )
    }

    #[allow(clippy::too_many_arguments)]
    fn render_keycast_slider_row(
        &self,
        id_prefix: &'static str,
        kind: KeycastSliderKind,
        label: String,
        desc: Option<String>,
        value_text: String,
        dec_label: &'static str,
        inc_label: &'static str,
        on_step: impl Fn(&mut Self, i32, &mut Context<Self>) + Copy + 'static,
        t: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> Div {
        let rtl = self.i18n.is_rtl();
        let mk_step = |suffix: &'static str, lbl: &'static str, dir: i32, cx: &mut Context<Self>| {
            coop_button(SharedString::from(format!("{id_prefix}-{suffix}")), lbl, None, ButtonKind::Secondary, t)
                .h(px(26.)).min_w(px(42.)).px(px(8.))
                .on_click(cx.listener(move |this, _, _, cx| on_step(this, dir, cx)))
        };
        let step_dec = mk_step("dec", dec_label, -1, cx);
        let step_inc = mk_step("inc", inc_label, 1, cx);
        let readout = div()
            .flex().items_center().justify_center().flex_shrink_0().whitespace_nowrap()
            .min_w(px(64.)).h(px(26.)).px(px(8.)).rounded(px(t.radius_control))
            .bg(t.surface).border_1().border_color(t.line)
            .text_caption_regular().font_family(cached_mono_font())
            .font_features(tabular_num_features()).text_color(t.text)
            .child(value_text);
        div()
            .flex().flex_col().gap(px(6.)).w_full()
            .child(
                div().flex().when(rtl, |d| d.flex_row_reverse()).items_center().justify_between().gap(px(8.))
                    .child(
                        div().flex().flex_col().min_w_0().flex_1().gap(px(2.))
                            .child(div().text_ui_regular().text_color(t.text).when(rtl, |d| d.text_right()).child(label))
                            .when_some(desc, |d, txt| {
                                d.child(div().text_caption_regular().text_color(t.text_2).when(rtl, |d| d.text_right()).child(txt))
                            }),
                    )
                    .child(readout),
            )
            .child(
                div().flex().flex_row().items_center().gap(px(8.)).w_full()
                    .child(step_dec)
                    .child(self.render_keycast_slider_track(id_prefix, kind, t, cx))
                    .child(step_inc),
            )
    }

    fn render_keycast_action_bar(&self, t: &CoopThemeTokens, cx: &mut Context<Self>) -> Div {
        let rtl = self.i18n.is_rtl();
        let code = self.i18n.code();
        let active = self.keycast_reposition_active;
        let repo_label = keycast_copy(code, if active { KeycastCopy::RepositionLock } else { KeycastCopy::RepositionStart });
        div()
            .flex().flex_col().gap(px(8.)).w_full()
            .child(
                div().flex().when(rtl, |d| d.flex_row_reverse()).flex_wrap().items_center().gap(px(8.))
                    .child(
                        coop_button("keycast-preview-now", self.i18n.text("keycast.testKeycast"), Some("tool-keycast"), ButtonKind::Secondary, t)
                            .on_click(cx.listener(|this, _, _, cx| this.submit_keycast_payload("preview", true, cx))),
                    )
                    .child(
                        coop_button(
                            "keycast-reposition-toggle",
                            repo_label,
                            Some(if active { "act-check" } else { "tool-mouse-gesture" }),
                            if active { ButtonKind::Primary } else { ButtonKind::Secondary },
                            t,
                        )
                        .on_click(cx.listener(|this, _, _, cx| this.toggle_keycast_reposition(cx))),
                    )
                    .child(
                        coop_button("keycast-reset-defaults", self.i18n.text("keycast.resetDefaults"), Some("act-undo"), ButtonKind::Ghost, t)
                            .on_click(cx.listener(|this, _, _, cx| this.reset_keycast_defaults(cx))),
                    ),
            )
            .when(active, |d| {
                d.child(
                    div().w_full().px(px(12.)).py(px(8.)).rounded(px(t.radius_control))
                        .bg(t.accent_soft).border_1().border_color(t.accent)
                        .text_caption_regular().text_color(t.text).when(rtl, |el| el.text_right())
                        .child(keycast_copy(code, KeycastCopy::RepositionHint)),
                )
            })
    }

    fn render_keycast_position_section(&self, t: &CoopThemeTokens, cx: &mut Context<Self>) -> Div {
        let rtl = self.i18n.is_rtl();
        let code = self.i18n.code();
        let active_pos = normalize_keycast_position(&self.settings.keycast_position);
        let (hover_bg, press_bg, focus_col) = (t.hover, t.press, t.accent);
        let pos_rows: [[(&'static str, &'static str, u8, bool); 3]; 2] = [
            [
                ("top_left", "keycast.posTopLeft", 0, true),
                ("top_center", "keycast.posTopCenter", 1, true),
                ("top_right", "keycast.posTopRight", 2, true),
            ],
            [
                ("bottom_left", "keycast.posBottomLeft", 0, false),
                ("bottom_center", "keycast.posBottomCenter", 1, false),
                ("bottom_right", "keycast.posBottomRight", 2, false),
            ],
        ];
        // Physical screen left/center/right never reverses in RTL locales.
        let mut screen_grid = div()
            .flex().flex_col().gap(px(6.)).w_full().max_w(px(420.)).p(px(8.))
            .rounded(px(t.radius_card)).bg(t.tile).border_1().border_color(t.line);
        for row_items in pos_rows {
            let mut line = div().flex().flex_row().gap(px(6.)).w_full();
            for (pos_id, key, align, is_top) in row_items {
                let selected = active_pos == pos_id;
                let anchor_bar = div()
                    .flex().flex_row().w_full()
                    .when(align == 0, |d| d.justify_start())
                    .when(align == 1, |d| d.justify_center())
                    .when(align == 2, |d| d.justify_end())
                    .child(
                        div().w(px(18.)).h(px(4.)).rounded(px(2.))
                            .bg(if selected { t.accent } else { t.text_3 }),
                    );
                let caption = div()
                    .w_full().truncate().text_center().text_caption_regular()
                    .text_color(if selected { t.text } else { t.text_2 })
                    .child(self.i18n.text(key));
                let cell = div()
                    .id(SharedString::from(format!("keycast-pos-{pos_id}")))
                    .tab_index(0).cursor_pointer().flex().flex_col().justify_between()
                    .flex_1().min_w_0().h(px(48.)).px(px(6.)).py(px(6.))
                    .rounded(px(t.radius_control)).border_1()
                    .border_color(if selected { t.accent } else { t.line })
                    .when(selected, |d| d.bg(t.surface))
                    .hover(move |d| if selected { d } else { d.bg(hover_bg) })
                    .active(move |d| d.bg(press_bg))
                    .focus_visible(move |d| d.border_color(focus_col))
                    .on_click(cx.listener(move |this, _, _, cx| {
                        if this.keycast_reposition_active {
                            this.keycast_reposition_active = false;
                            this.submit_keycast_payload("reposition off", false, cx);
                        }
                        this.persist_edit(cx, |s| s.keycast_position = pos_id.to_string());
                        this.submit_keycast_payload("preview", false, cx);
                    }));
                line = line.child(if is_top {
                    cell.child(anchor_bar).child(caption)
                } else {
                    cell.child(caption).child(anchor_bar)
                });
            }
            screen_grid = screen_grid.child(line);
        }
        let custom_selected = active_pos == "custom";
        let x_slider = self.render_keycast_slider_row(
            "keycast-custom-x", KeycastSliderKind::CustomX,
            keycast_copy(code, KeycastCopy::AxisX).to_string(), None,
            format!("{:.1}%", self.settings.keycast_custom_x), "-2%", "+2%",
            |this, dir, cx| {
                let next = clamp_keycast_pct(this.settings.keycast_custom_x + (dir as f32) * 2.0, DEFAULT_KEYCAST_CUSTOM_X);
                this.persist_edit(cx, |s| { s.keycast_position = "custom".to_string(); s.keycast_custom_x = next; });
                this.send_live_slider_ipc(KeycastSliderKind::CustomX, cx);
            },
            t, cx,
        );
        let y_slider = self.render_keycast_slider_row(
            "keycast-custom-y", KeycastSliderKind::CustomY,
            keycast_copy(code, KeycastCopy::AxisY).to_string(), None,
            format!("{:.1}%", self.settings.keycast_custom_y), "-2%", "+2%",
            |this, dir, cx| {
                let next = clamp_keycast_pct(this.settings.keycast_custom_y + (dir as f32) * 2.0, DEFAULT_KEYCAST_CUSTOM_Y);
                this.persist_edit(cx, |s| { s.keycast_position = "custom".to_string(); s.keycast_custom_y = next; });
                this.send_live_slider_ipc(KeycastSliderKind::CustomY, cx);
            },
            t, cx,
        );
        let custom_card = div()
            .id("keycast-pos-custom-card")
            .flex().flex_col().gap(px(10.)).w_full().p(px(12.))
            .rounded(px(t.radius_control)).border_1()
            .border_color(if custom_selected { t.accent } else { t.line })
            .bg(if custom_selected { t.surface } else { t.tile })
            .child(
                div()
                    .id("keycast-pos-custom-header")
                    .cursor_pointer().flex().flex_col().gap(px(2.)).w_full()
                    .on_click(cx.listener(|this, _, _, cx| {
                        this.persist_edit(cx, |s| s.keycast_position = "custom".to_string());
                        this.send_live_slider_ipc(KeycastSliderKind::CustomX, cx);
                    }))
                    .child(
                        div().flex().when(rtl, |d| d.flex_row_reverse()).items_center().gap(px(8.))
                            .child(
                                div().flex().items_center().justify_center().flex_shrink_0()
                                    .size(px(14.)).rounded_full().border_1()
                                    .border_color(if custom_selected { t.accent } else { t.text_3 })
                                    .when(custom_selected, |d| {
                                        d.child(div().size(px(6.)).rounded_full().bg(t.accent))
                                    }),
                            )
                            .child(
                                div().text_ui_regular().text_color(t.text)
                                    .child(keycast_copy(code, KeycastCopy::CustomPosTitle)),
                            ),
                    )
                    .child(
                        div().text_caption_regular().text_color(t.text_2)
                            .when(rtl, |d| d.text_right())
                            .child(keycast_copy(code, KeycastCopy::CustomPosDesc)),
                    ),
            )
            .child(x_slider)
            .child(y_slider);
        div()
            .flex().flex_col().gap(px(10.)).w_full()
            .child(
                div().text_ui_regular().text_color(t.text)
                    .when(rtl, |d| d.text_right())
                    .child(self.i18n.text("keycast.positionSection")),
            )
            .child(screen_grid)
            .child(custom_card)
    }

    fn render_keycast_appearance_section(&self, t: &CoopThemeTokens, cx: &mut Context<Self>) -> Div {
        let (rtl, code) = (self.i18n.is_rtl(), self.i18n.code());
        let font_slider = self.render_keycast_slider_row(
            "keycast-font-size", KeycastSliderKind::FontSize,
            self.i18n.text("keycast.fontSize"), Some(self.i18n.text("keycast.fontSizeDesc")),
            format!("{} px", self.settings.keycast_font_size), "-2", "+2",
            |this, dir, cx| {
                let next = (this.settings.keycast_font_size as i32 + dir * 2).clamp(14, 64) as u32;
                this.persist_edit(cx, |s| s.keycast_font_size = next);
                this.send_live_slider_ipc(KeycastSliderKind::FontSize, cx);
            },
            t, cx,
        );
        let presets = [(18, KeycastCopy::SizeSmall), (28, KeycastCopy::SizeStandard), (38, KeycastCopy::SizeLarge), (52, KeycastCopy::SizeXLarge)];
        let mut preset_row = div().flex().when(rtl, |d| d.flex_row_reverse()).flex_wrap().items_center().gap(px(6.));
        for (px_val, tag) in presets {
            let active = self.settings.keycast_font_size == px_val;
            let label = format!("{} · {px_val} px", keycast_copy(code, tag));
            preset_row = preset_row.child(
                coop_button(
                    SharedString::from(format!("keycast-font-preset-{px_val}")),
                    label, None, if active { ButtonKind::Primary } else { ButtonKind::Secondary }, t,
                )
                .h(px(28.)).px(px(10.))
                .on_click(cx.listener(move |this, _, _, cx| {
                    this.persist_edit(cx, |s| s.keycast_font_size = px_val);
                    this.send_live_slider_ipc(KeycastSliderKind::FontSize, cx);
                })),
            );
        }
        let opacity_slider = self.render_keycast_slider_row(
            "keycast-opacity", KeycastSliderKind::Opacity,
            self.i18n.text("keycast.opacity"), Some(self.i18n.text("keycast.opacityDesc")),
            format!("{}%", self.settings.keycast_opacity), "-5%", "+5%",
            |this, dir, cx| {
                let next = (this.settings.keycast_opacity as i32 + dir * 5).clamp(20, 100) as u32;
                this.persist_edit(cx, |s| s.keycast_opacity = next);
                this.send_live_slider_ipc(KeycastSliderKind::Opacity, cx);
            },
            t, cx,
        );
        div()
            .flex().flex_col().gap(px(12.)).w_full().p(px(12.))
            .rounded(px(t.radius_control)).bg(t.tile).border_1().border_color(t.line)
            .child(div().text_ui_regular().text_color(t.text).when(rtl, |d| d.text_right()).child(self.i18n.text("keycast.appearanceSection")))
            .child(font_slider)
            .child(preset_row)
            .child(div().h(px(1.)).w_full().bg(t.line))
            .child(opacity_slider)
    }

    fn render_keycast_filter_section(&self, t: &CoopThemeTokens, cx: &mut Context<Self>) -> Div {
        let rtl = self.i18n.is_rtl();
        let active_mode = normalize_keycast_filter_mode(&self.settings.keycast_filter_mode);
        let (hover_bg, press_bg, focus_col) = (t.hover, t.press, t.accent);
        let tiers: [(&'static str, &'static str, &'static str, &[&'static str]); 4] = [
            ("shortcuts_and_confirm", "keycast.filterSmartShortcuts", "keycast.filterSmartShortcutsDesc", &["Ctrl+C", "Enter"]),
            ("shortcuts_only", "keycast.onlyShortcuts", "keycast.onlyShortcutsDesc", &["Ctrl+C", "Esc"]),
            ("with_single_modifiers", "keycast.filterWithModifiers", "keycast.filterWithModifiersDesc", &["Alt", "Win"]),
            ("all_keys", "keycast.filterAllKeys", "keycast.filterAllKeysDesc", &["A", "Ctrl+C"]),
        ];
        let mut tier_grid = div()
            .flex().flex_wrap().gap(px(8.)).w_full()
            .when(rtl, |d| d.flex_row_reverse());
        for (mode_id, title_key, desc_key, samples) in tiers {
            let selected = active_mode == mode_id;
            let radio_dot = div()
                .flex().items_center().justify_center().flex_shrink_0()
                .size(px(14.)).rounded_full().border_1()
                .border_color(if selected { t.accent } else { t.text_3 })
                .when(selected, |d| d.child(div().size(px(6.)).rounded_full().bg(t.accent)));
            let tier_card = div()
                .id(SharedString::from(format!("keycast-tier-{mode_id}")))
                .tab_index(0).cursor_pointer().flex().flex_col().gap(px(6.))
                .flex_1().min_w(px(230.)).p(px(10.))
                .rounded(px(t.radius_control)).border_1()
                .border_color(if selected { t.accent } else { t.line })
                .bg(if selected { t.surface } else { t.tile })
                .hover(move |d| if selected { d } else { d.bg(hover_bg) })
                .active(move |d| d.bg(press_bg))
                .focus_visible(move |d| d.border_color(focus_col))
                .on_click(cx.listener(move |this, _, _, cx| {
                    this.persist_edit(cx, |s| s.keycast_filter_mode = mode_id.to_string());
                }))
                .child(
                    div().flex().items_center().justify_between().gap(px(8.))
                        .when(rtl, |d| d.flex_row_reverse())
                        .child(
                            div().flex().items_center().gap(px(8.)).min_w_0().flex_1()
                                .when(rtl, |d| d.flex_row_reverse())
                                .child(radio_dot)
                                .child(
                                    div().min_w_0().flex_1().text_ui_regular().text_color(t.text)
                                        .when(rtl, |d| d.text_right())
                                        .child(self.i18n.text(title_key)),
                                ),
                        )
                        .child(coop_keycap_row(samples, t, false)),
                )
                .child(
                    div().text_caption_regular().text_color(t.text_2)
                        .when(rtl, |d| d.text_right())
                        .child(self.i18n.text(desc_key)),
                );
            tier_grid = tier_grid.child(tier_card);
        }
        div()
            .flex().flex_col().gap(px(8.)).w_full()
            .child(
                div().text_ui_regular().text_color(t.text)
                    .when(rtl, |d| d.text_right())
                    .child(self.i18n.text("keycast.filterSection")),
            )
            .child(tier_grid)
    }

    fn render_keycast_toggle_row(
        &self,
        id: &'static str,
        title_key: &'static str,
        desc_key: &'static str,
        checked: bool,
        on_toggle: impl Fn(&mut Self, &mut Context<Self>) + 'static,
        t: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> Div {
        let rtl = self.i18n.is_rtl();
        div()
            .flex().when(rtl, |d| d.flex_row_reverse()).items_center().justify_between().gap(px(12.)).w_full()
            .child(
                div().flex().flex_col().min_w_0().flex_1().gap(px(2.))
                    .child(div().text_ui_regular().text_color(t.text).when(rtl, |d| d.text_right()).child(self.i18n.text(title_key)))
                    .child(div().text_caption_regular().text_color(t.text_2).when(rtl, |d| d.text_right()).child(self.i18n.text(desc_key))),
            )
            .child(coop_switch(id, checked, false, t).on_click(cx.listener(move |this, _, _, cx| on_toggle(this, cx))))
    }

    fn render_keycast_behavior_section(&self, t: &CoopThemeTokens, cx: &mut Context<Self>) -> Div {
        let rtl = self.i18n.is_rtl();
        let dur_ms = self.settings.keycast_duration;
        let dur_slider = self.render_keycast_slider_row(
            "keycast-duration", KeycastSliderKind::Duration,
            self.i18n.text("keycast.displayDuration"), Some(self.i18n.text("keycast.displayDurationDesc")),
            format!("{:.1} s", dur_ms as f32 / 1000.0), "-500", "+500",
            |this, dir, cx| {
                let next = (this.settings.keycast_duration as i32 + dir * 500).clamp(600, 10000) as u32;
                this.persist_edit(cx, |s| s.keycast_duration = next);
                this.send_live_slider_ipc(KeycastSliderKind::Duration, cx);
            },
            t, cx,
        );
        let mut dur_presets = div().flex().when(rtl, |d| d.flex_row_reverse()).flex_wrap().items_center().gap(px(6.));
        for (ms, label) in [(1000u32, "1.0 s"), (2500, "2.5 s"), (4000, "4.0 s"), (6000, "6.0 s")] {
            let active = dur_ms == ms;
            dur_presets = dur_presets.child(
                coop_button(
                    SharedString::from(format!("keycast-dur-preset-{ms}")),
                    label, None, if active { ButtonKind::Primary } else { ButtonKind::Secondary }, t,
                )
                .h(px(28.)).px(px(10.))
                .on_click(cx.listener(move |this, _, _, cx| {
                    this.persist_edit(cx, |s| s.keycast_duration = ms);
                    this.send_live_slider_ipc(KeycastSliderKind::Duration, cx);
                })),
            );
        }
        let merge_on = self.settings.keycast_merge_keys;
        let merge_row = self.render_keycast_toggle_row(
            "keycast-merge-keys-sw", "keycast.mergeRecentKeys", "keycast.mergeRecentKeysDesc", merge_on,
            |this, cx| {
                let next = !this.settings.keycast_merge_keys;
                this.persist_edit(cx, |s| s.keycast_merge_keys = next);
                this.submit_keycast_payload(if next { "merge on" } else { "merge off" }, false, cx);
            },
            t, cx,
        );
        let merge_slider = self.render_keycast_slider_row(
            "keycast-merge-timeout", KeycastSliderKind::MergeTimeout,
            self.i18n.text("keycast.mergeTimeout"), Some(self.i18n.text("keycast.mergeTimeoutDesc")),
            format!("{} ms", self.settings.keycast_merge_timeout), "-200", "+200",
            |this, dir, cx| {
                let next = (this.settings.keycast_merge_timeout as i32 + dir * 200).clamp(200, 5000) as u32;
                this.persist_edit(cx, |s| s.keycast_merge_timeout = next);
                this.send_live_slider_ipc(KeycastSliderKind::MergeTimeout, cx);
            },
            t, cx,
        );
        let bypass_row = self.render_keycast_toggle_row(
            "keycast-bypass-fullscreen-sw", "keycast.autoBypassFullscreen", "keycast.autoBypassFullscreenDesc",
            self.settings.keycast_bypass_fullscreen,
            |this, cx| {
                let next = !this.settings.keycast_bypass_fullscreen;
                this.persist_edit(cx, |s| s.keycast_bypass_fullscreen = next);
                this.submit_keycast_payload(if next { "fullscreen_bypass on" } else { "fullscreen_bypass off" }, false, cx);
            },
            t, cx,
        );
        div()
            .flex().flex_col().gap(px(12.)).w_full().p(px(12.))
            .rounded(px(t.radius_control)).bg(t.tile).border_1().border_color(t.line)
            .child(div().text_ui_regular().text_color(t.text).when(rtl, |d| d.text_right()).child(self.i18n.text("keycast.motionSection")))
            .child(dur_slider).child(dur_presets)
            .child(div().h(px(1.)).w_full().bg(t.line))
            .child(merge_row).when(merge_on, |d| d.child(merge_slider))
            .child(div().h(px(1.)).w_full().bg(t.line))
            .child(bypass_row)
    }

    pub(crate) fn keycast_controls(&self, t: &CoopThemeTokens, cx: &mut Context<Self>) -> impl IntoElement {
        div()
            .flex().flex_col().gap(px(16.)).w_full().p(px(18.))
            .child(self.render_keycast_action_bar(t, cx))
            .child(self.render_keycast_position_section(t, cx))
            .child(self.render_keycast_appearance_section(t, cx))
            .child(self.render_keycast_filter_section(t, cx))
            .child(self.render_keycast_behavior_section(t, cx))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::i18n::LOCALE_SPECS;

    #[test]
    fn keycast_copy_covers_all_16_locales_and_arabic_rtl() {
        let keys = [
            KeycastCopy::RepositionStart, KeycastCopy::RepositionLock, KeycastCopy::RepositionHint,
            KeycastCopy::CustomPosTitle, KeycastCopy::CustomPosDesc, KeycastCopy::AxisX,
            KeycastCopy::AxisY, KeycastCopy::SizeSmall, KeycastCopy::SizeStandard,
            KeycastCopy::SizeLarge, KeycastCopy::SizeXLarge,
        ];
        for spec in LOCALE_SPECS {
            for key in keys {
                let s = keycast_copy(spec.code, key);
                assert!(!s.trim().is_empty(), "empty keycast copy for {}", spec.code);
                if spec.code == "ar" {
                    assert!(s.chars().any(|c| ('\u{0600}'..='\u{06FF}').contains(&c)), "missing Arabic script");
                }
            }
        }
    }

    #[test]
    fn keycast_slider_ratio_roundtrips_and_clamps() {
        let mut s = SettingsSnapshot::default();
        assert!(apply_slider_ratio(&mut s, KeycastSliderKind::CustomX, 0.525));
        assert_eq!(s.keycast_position, "custom");
        assert!((s.keycast_custom_x - 52.5).abs() < 0.05);
        assert!(apply_slider_ratio(&mut s, KeycastSliderKind::CustomY, 1.5));
        assert!((s.keycast_custom_y - 100.0).abs() < 0.05);
        assert!(apply_slider_ratio(&mut s, KeycastSliderKind::FontSize, 0.0));
        assert_eq!(s.keycast_font_size, 14);
        assert!(apply_slider_ratio(&mut s, KeycastSliderKind::FontSize, 1.0));
        assert_eq!(s.keycast_font_size, 64);
        assert!(apply_slider_ratio(&mut s, KeycastSliderKind::Opacity, 0.5));
        assert_eq!(s.keycast_opacity, 60);
        assert!(apply_slider_ratio(&mut s, KeycastSliderKind::Duration, 0.0));
        assert_eq!(s.keycast_duration, 600);
        assert!(apply_slider_ratio(&mut s, KeycastSliderKind::MergeTimeout, 1.0));
        assert_eq!(s.keycast_merge_timeout, 5000);
        assert!((slider_ratio_for(&s, KeycastSliderKind::MergeTimeout) - 1.0).abs() < 1e-4);
    }
}
