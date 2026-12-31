// Purpose: Resolve shell gestures separately from explicit Kernel.v1 operations.
// Entry: route, CoopShellView::launch.
// Scope: Main shell only. Host events and hotkeys never enter this router.
// Ownership: GPUI owns selectors and auxiliary views, the host owns tool execution.
// Thread: Route on UI, read bounded Lua input off UI, submit via the serial IPC worker.
// Failure: Cancellation sends nothing. No automatic retry or synthetic success.

use super::{
    App, ColorSchemeMode, Context, CoopShellView, CoopThemeTokens, KernelCommand, ThemeVariant,
};
use crate::primitives::{coop_button, coop_switch, ButtonKind};
use crate::views::{quicklook, AuxiliarySurfaceKind as Surface};
use gpui_kit::prelude::FluentBuilder as _;
use gpui_kit::{
    div, px, InteractiveElement, MouseButton, ParentElement, PathPromptOptions, SharedString,
    StatefulInteractiveElement, Styled,
};
use std::cell::RefCell;
use std::collections::{HashMap, HashSet};
use std::io::Read;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

const BURST_COOLDOWN_MS: u64 = 150;

#[derive(Default)]
pub(crate) struct LaunchGate {
    picker_active: bool,
    in_flight_tools: HashSet<u16>,
    last_burst: HashMap<u16, (String, Instant)>,
}

impl LaunchGate {
    pub(crate) fn try_begin_picker(&mut self) -> bool {
        if self.picker_active {
            return false;
        }
        self.picker_active = true;
        true
    }

    pub(crate) fn end_picker(&mut self) {
        self.picker_active = false;
    }

    pub(crate) fn try_begin_dispatch(&mut self, tool_id: u16, payload: &str, now: Instant) -> bool {
        if self.in_flight_tools.contains(&tool_id) {
            return false;
        }
        if let Some((last_payload, last_at)) = self.last_burst.get(&tool_id) {
            if last_payload == payload
                && now.saturating_duration_since(*last_at)
                    < Duration::from_millis(BURST_COOLDOWN_MS)
            {
                return false;
            }
        }
        self.in_flight_tools.insert(tool_id);
        self.last_burst.insert(tool_id, (payload.to_owned(), now));
        true
    }

    pub(crate) fn end_dispatch(&mut self, tool_id: u16) {
        self.in_flight_tools.remove(&tool_id);
    }
}

thread_local! {
    static LAUNCH_GATE: RefCell<LaunchGate> = RefCell::new(LaunchGate::default());
}

struct PickerGuard;
impl PickerGuard {
    fn begin() -> Option<Self> {
        // A rejected request must not construct a guard. Its Drop would
        // re-borrow the gate and incorrectly release the active request.
        LAUNCH_GATE
            .with(|gate| gate.borrow_mut().try_begin_picker())
            .then(|| Self)
    }
}
impl Drop for PickerGuard {
    fn drop(&mut self) {
        let _ = LAUNCH_GATE.try_with(|gate| gate.borrow_mut().end_picker());
    }
}

struct DispatchGuard(u16);
impl DispatchGuard {
    fn failed(&self) {
        LAUNCH_GATE.with(|gate| {
            gate.borrow_mut().last_burst.remove(&self.0);
        });
    }
    fn begin(tool_id: u16, payload: &str) -> Option<Self> {
        LAUNCH_GATE
            .with(|gate| {
                gate.borrow_mut()
                    .try_begin_dispatch(tool_id, payload, Instant::now())
            })
            .then(|| Self(tool_id))
    }
}
impl Drop for DispatchGuard {
    fn drop(&mut self) {
        let _ = LAUNCH_GATE.try_with(|gate| gate.borrow_mut().end_dispatch(self.0));
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub(crate) enum Launch {
    Show(Surface),
    Palette,
    Pick(FileAction),
    Workspace,
    Phrases,
    SendThenShow(u16, String, Surface),
    Send(u16, String),
    Preview(PathBuf),
    OcrImage(PathBuf),
    Error(&'static str),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum FileAction {
    Preview,
    CheckLua,
    Photo,
    Scan,
}

pub(crate) fn after_ack(
    surface: Option<Surface>,
    outcome: &super::KernelIpcOutcome,
) -> Option<Surface> {
    surface.filter(|_| outcome.is_ok())
}

fn default_requested(input: &str) -> bool {
    match input {
        "" | "home_hero" | "home_quick" | "module_preview" | "module_toolbar" | "module_list" | "command_palette" => {
            true
        }
        // Only consume the exact settings trial envelope. JSON jobs remain opaque.
        s if s.starts_with('{') && s.contains("settings_sandbox") => {
            serde_json::from_str::<serde_json::Value>(s)
                .ok()
                .is_some_and(|v| {
                    v.as_object().is_some_and(|o| o.len() == 3)
                        && v["source"] == "settings_sandbox"
                        && v["enabled"].is_boolean()
                        && v["step"].is_u64()
                })
        }
        _ => false,
    }
}

pub(crate) fn route(
    id: u16,
    input: &str,
    variant: ThemeVariant,
    mode: ColorSchemeMode,
    format: &str,
) -> Launch {
    use Launch::*;
    if !(1..=32).contains(&id) {
        return Error("coop.shell.unavailable");
    }
    if id == 12 && input == "show" {
        return Show(Surface::Ocr);
    }
    if id == 12 && crate::host_events::valid_surface_path(input) {
        return OcrImage(input.into());
    }
    if !default_requested(input) {
        if id == 26 && !valid_path(Path::new(input)) {
            return Error("coop.shell.image");
        }
        return Send(id, input.into());
    }
    let payload = match id {
        1 | 2 => return Show(Surface::OmniSearch),
        3 => return Palette,
        4 => "show", // Requires a foreground file dialog.
        5 => return Pick(FileAction::Preview),
        6 => "--help",
        7 | 8 => return Send(id, format!("{}.{}", variant.id(), mode.id())),
        9 => "auto", // Bare mode opens Scroll's validated region picker.
        10 => "clipboard",
        11 | 14 | 15 => "show",
        21 => return Phrases,
        12 => return Show(Surface::Ocr),
        13 => return Show(Surface::TranslatorWindow),
        16 | 17 => "toggle",
        18 | 22 | 23 | 25 => "on",
        19 => return Pick(FileAction::CheckLua),
        20 => return SendThenShow(20, "show".into(), Surface::ClipboardDrawer),
        24 => return Workspace,
        26 => return Pick(FileAction::Photo),
        27 => return Pick(FileAction::Scan),
        28 => return Show(Surface::TodoWindow),
        29 => match format {
            "hex" | "rgb" | "oklch" | "hsl" => format,
            _ => "pick",
        },
        30 => ":port",
        31 | 32 => return Show(Surface::TrayBento),
        _ => return Error("coop.shell.unavailable"),
    };
    Send(id, payload.into())
}

fn valid_path(path: &Path) -> bool {
    path.is_absolute()
        && path.to_str().is_some_and(|s| {
            s.len() <= 131072
                && s.encode_utf16().count() <= 32768
                && !s.contains(['\0', '"'])
                && !s.starts_with(r"\\.\")
        })
}

// Mirrors kSupportedExtensions in the standalone viewer. Decoding stays in that process.
const IMAGES: &[&str] = &[
    "jpg", "jpeg", "jpe", "jfif", "pjpeg", "png", "apng", "webp", "gif", "bmp", "dib", "rle",
    "ico", "cur", "tif", "tiff", "svg", "svgz", "psd", "psb", "avif", "heic", "heif", "hif", "wdp",
    "hdp", "jxr", "tga", "qoi", "ppm", "pgm", "pbm", "dds", "dng", "cr2", "cr3", "nef", "arw",
    "orf", "rw2", "pef", "raf", "srw",
];

impl FileAction {
    pub(crate) fn selection(self, paths: Option<Vec<PathBuf>>) -> Option<Launch> {
        let mut paths = paths?;
        Some(if paths.len() == 1 {
            self.selected(paths.remove(0))
        } else {
            Launch::Error("coop.shell.failed")
        })
    }

    pub(crate) fn selected(self, path: PathBuf) -> Launch {
        use Launch::*;
        let invalid = Error(if self == Self::Photo {
            "coop.shell.image"
        } else {
            "coop.shell.failed"
        });
        if !valid_path(&path) {
            return invalid;
        }
        let ext = path
            .extension()
            .and_then(|s| s.to_str())
            .unwrap_or_default();
        match self {
            Self::Preview => Preview(path),
            Self::Photo if IMAGES.iter().any(|v| v.eq_ignore_ascii_case(ext)) => {
                Send(26, path.to_string_lossy().into_owned())
            }
            Self::Scan => Send(27, format!("scan {}", path.display())),
            Self::CheckLua if ext.eq_ignore_ascii_case("lua") => {
                const LIMIT: u64 = 16 * 1024;
                let mut source = String::new();
                let Ok(file) = std::fs::File::open(path) else {
                    return invalid;
                };
                if !file.metadata().is_ok_and(|m| m.is_file())
                    || file.take(LIMIT + 1).read_to_string(&mut source).is_err()
                    || source.len() > LIMIT as usize
                    || source.contains('\0')
                    || source.trim().is_empty()
                {
                    return invalid;
                }
                Send(
                    19,
                    format!("check {}", source.trim_start_matches('\u{feff}')),
                )
            }
            _ => invalid,
        }
    }
}

fn workspace_slot_window_count(data_dir: &Path, slot: u8) -> Option<u32> {
    let path = data_dir.join("workspaces").join(format!("slot-{slot}.cws"));
    let mut file = std::fs::File::open(path).ok()?;
    let mut header = [0u8; 8];
    file.read_exact(&mut header).ok()?;
    if &header[..4] != b"CWS1" {
        return None;
    }
    let count = u32::from_le_bytes([header[4], header[5], header[6], header[7]]);
    (1..=256).contains(&count).then_some(count)
}

impl CoopShellView {
    pub(super) fn launch(&mut self, action: Launch, cx: &mut Context<Self>) {
        match action {
            Launch::Send(tool_id, payload) => {
                self.dispatch_guarded(tool_id, payload, None, cx);
                return;
            }
            Launch::Show(kind) => {
                self.status_key(true, "coop.shell.ready");
                self.show_surface(kind, cx);
            }
            Launch::Palette => {
                // A click may still be borrowing the shell and its window.
                let handle = self.home_window;
                let shell = cx.entity().downgrade();
                App::defer(cx, move |cx| {
                    let _ = handle.update(cx, |_, window, cx| {
                        let _ = shell.update(cx, |this, cx| this.open_palette(window, cx));
                    });
                });
                return;
            }
            Launch::SendThenShow(tool_id, payload, kind) => {
                self.dispatch_guarded(tool_id, payload, Some(kind), cx);
                return;
            }
            Launch::Pick(picker) => self.pick_file(picker, cx),
            Launch::OcrImage(path) => {
                self.status_key(true, "coop.shell.ready");
                let shared = self.shared_context();
                App::defer(cx, move |cx| {
                    crate::views::ocr::open_ocr(shared, Some(path), cx)
                });
            }
            Launch::Preview(path) => {
                self.status_key(true, "coop.shell.ready");
                let shared = self.shared_context();
                App::defer(cx, move |cx| {
                    quicklook::open_quicklook_for_path(shared, path, cx)
                });
            }
            Launch::Phrases => {
                let shared = self.shared_context();
                App::defer(cx, move |cx| {
                    crate::views::clipboard::open_phrases(shared, cx)
                });
            }
            Launch::Workspace => {
                self.workspace_slot = Some(1);
                self.confirm_save = false;
            }
            Launch::Error(key) => self.status_key(false, key),
        }
        cx.notify();
    }

    fn dispatch_guarded(
        &mut self,
        tool_id: u16,
        payload: String,
        surface: Option<Surface>,
        cx: &mut Context<Self>,
    ) {
        let Some(guard) = DispatchGuard::begin(tool_id, &payload) else {
            return;
        };
        let request = self.ipc.submit(KernelCommand::Summon { tool_id, payload });
        self.status_key(true, "coop.shell.ready");
        cx.notify();
        cx.spawn(async move |this, cx| {
            let _guard = guard;
            let outcome = request.await;
            if !outcome.is_ok() {
                _guard.failed();
            }
            drop(_guard);
            let _ = this.update(cx, |this, cx| {
                if let Some(kind) = after_ack(surface, &outcome) {
                    this.show_surface(kind, cx);
                }
                this.record_ipc_outcome(outcome);
                cx.notify();
            });
        })
        .detach();
    }

    pub(super) fn show_surface(&self, kind: Surface, cx: &mut Context<Self>) {
        let shared = self.shared_context();
        App::defer(cx, move |cx| kind.show(shared, cx));
    }

    fn pick_file(&mut self, picker: FileAction, cx: &mut Context<Self>) {
        let Some(guard) = PickerGuard::begin() else {
            return;
        };
        let request = cx.prompt_for_paths(PathPromptOptions {
            files: true,
            directories: false,
            multiple: false,
            prompt: Some(
                self.i18n
                    .text(match picker {
                        FileAction::Photo => "coop.shell.viewer",
                        FileAction::CheckLua => "coop.shell.script",
                        _ => "coop.toolbar.open",
                    })
                    .into(),
            ),
        });
        cx.spawn(async move |this, cx| {
            let _guard = guard;
            let action = match request.await {
                Ok(Ok(paths)) => {
                    cx.background_executor()
                        .spawn(async move { picker.selection(paths) })
                        .await
                }
                _ => Some(Launch::Error("coop.shell.failed")),
            };
            drop(_guard);
            if let Some(action) = action {
                let _ = this.update(cx, |this, cx| this.launch(action, cx));
            }
        })
        .detach();
    }

    pub(super) fn workspace_picker(
        &self,
        slot: u8,
        tokens: &CoopThemeTokens,
        cx: &mut Context<Self>,
    ) -> impl gpui_kit::IntoElement {
        use crate::typography::CoopTypographyExt;
        let rtl = self.i18n.is_rtl();
        let code = self.i18n.code();
        let mut slots = div().flex().flex_col().gap(px(6.));
        for row in 0..3 {
            let mut line = div().flex().gap(px(6.));
            for col in 1..=3 {
                let n = row * 3 + col;
                let active = slot == n;
                let saved_count = workspace_slot_window_count(&self.store.data_dir, n);
                let slot_state = match (saved_count, code) {
                    (Some(c), "zh") => format!("已存 {c} 窗"),
                    (Some(c), "zh-TW") => format!("已存 {c} 視窗"),
                    (Some(c), "ar") => format!("{c} نوافذ"),
                    (Some(c), _) => format!("{c} saved"),
                    (None, "zh" | "zh-TW") => "空槽位".to_string(),
                    (None, "ar") => "فارغ".to_string(),
                    (None, _) => "Empty".to_string(),
                };
                line = line.child(
                    div()
                        .id(SharedString::from(format!("workspace-{n}")))
                        .focusable()
                        .tab_index(0)
                        .flex()
                        .flex_col()
                        .items_center()
                        .justify_center()
                        .gap(px(3.))
                        .flex_1()
                        .h(px(64.))
                        .cursor_pointer()
                        .rounded(px(tokens.radius_control))
                        .border_1()
                        .border_color(if active { tokens.accent } else { tokens.tile })
                        .bg(if active { tokens.surface } else { tokens.tile })
                        .hover(|s| s.bg(tokens.hover))
                        .active(|s| s.bg(tokens.press))
                        .focus_visible(|s| s.border_color(tokens.text))
                        .on_click(cx.listener(move |this, _, _, cx| {
                            this.workspace_slot = Some(n);
                            this.confirm_save = false;
                            cx.notify();
                        }))
                        .child(
                            div()
                                .text_section_title()
                                .font_family(crate::typography::cached_mono_font())
                                .font_features(crate::typography::tabular_num_features())
                                .text_color(if active { tokens.text } else { tokens.text_2 })
                                .child(n.to_string()),
                        )
                        .child(
                            div()
                                .flex()
                                .items_center()
                                .gap(px(4.))
                                .when(saved_count.is_some(), |d| {
                                    d.child(
                                        div()
                                            .size(px(6.))
                                            .rounded_full()
                                            .bg(tokens.status_green()),
                                    )
                                })
                                .child(
                                    div()
                                        .text_caption_regular()
                                        .text_color(if saved_count.is_some() {
                                            tokens.text_2
                                        } else {
                                            tokens.text_3
                                        })
                                        .child(slot_state),
                                ),
                        ),
                );
            }
            slots = slots.child(line);
        }
        let launch_missing_lbl = match code {
            "zh" => "恢复时补启未运行应用",
            "zh-TW" => "還原時補啟未執行應用",
            "ar" => "تشغيل التطبيقات غير المفتوحة عند الاستعادة",
            _ => "Launch missing apps on restore",
        };
        let launch_row = div()
            .flex()
            .when(rtl, |d| d.flex_row_reverse())
            .items_center()
            .justify_between()
            .gap(px(10.))
            .px(px(2.))
            .child(
                div()
                    .text_caption_regular()
                    .text_color(tokens.text_2)
                    .child(launch_missing_lbl),
            )
            .child(
                coop_switch("ws-launch-missing", self.workspace_launch_missing, false, tokens)
                    .on_click(cx.listener(|this, _, _, cx| {
                        this.workspace_launch_missing = !this.workspace_launch_missing;
                        cx.notify();
                    })),
            );
        let save = self.i18n.text("common.save");
        let restore = self.i18n.text("windowManager.qsActRestore");
        let save_label = if self.confirm_save {
            format!("{} · {save} {slot}", self.i18n.text("common.confirm"))
        } else {
            format!("{save} {slot}")
        };
        let actions = div()
            .flex()
            .gap(px(8.0))
            .justify_end()
            .child(
                coop_button("ws-cancel", self.i18n.text("common.cancel"), None, ButtonKind::Secondary, tokens)
                    .on_click(cx.listener(|this, _, _, cx| {
                        this.workspace_slot = None;
                        this.confirm_save = false;
                        cx.notify();
                    })),
            )
            .child(
                coop_button("ws-restore", format!("{restore} {slot}"), None, ButtonKind::Secondary, tokens)
                    .min_w(px(88.))
                    .on_click(cx.listener(move |this, _, _, cx| {
                        let payload = if this.workspace_launch_missing {
                            format!("restore {slot} launch")
                        } else {
                            format!("restore {slot}")
                        };
                        this.workspace_slot = None;
                        this.confirm_save = false;
                        this.launch(Launch::Send(24, payload), cx);
                    })),
            )
            .child(
                coop_button("ws-save", save_label, None, ButtonKind::Primary, tokens)
                    .min_w(px(88.))
                    .on_click(cx.listener(move |this, _, _, cx| {
                        if this.confirm_save {
                            this.workspace_slot = None;
                            this.confirm_save = false;
                            this.launch(Launch::Send(24, format!("save {slot}")), cx);
                        } else {
                            this.confirm_save = true;
                            cx.notify();
                        }
                    })),
            );
        div()
            .id("workspace-picker-backdrop")
            .absolute()
            .inset_0()
            .occlude()
            .on_mouse_down(
                MouseButton::Left,
                cx.listener(|this, _, _, cx| {
                    this.workspace_slot = None;
                    this.confirm_save = false;
                    cx.notify();
                }),
            )
            .flex()
            .items_center()
            .justify_center()
            .bg(gpui_kit::hsla(
                0.,
                0.,
                0.,
                if tokens.dark { 0.46 } else { 0.20 },
            ))
            .child(
                div()
                    .id("workspace-picker-card")
                    .min_w(px(400.))
                    .shadow_lg()
                    .on_mouse_down(MouseButton::Left, |_, _, cx| cx.stop_propagation())
                    .flex()
                    .flex_col()
                    .p(px(24.))
                    .gap(px(16.))
                    .rounded(px(tokens.radius_card))
                    .bg(tokens.surface)
                    .border_1()
                    .border_color(tokens.line)
                    .child(
                        div()
                            .text_section_title()
                            .child(self.i18n.text("windowManager.tabWorkspaces")),
                    )
                    .child(slots)
                    .child(launch_row)
                    .child(actions),
            )
    }
}

#[cfg(test)]
mod m11_launch_tests {
    #[test]
    fn duplicate_requests_do_not_drop_or_reborrow_a_live_guard() {
        use super::{DispatchGuard, PickerGuard};
        let picker = PickerGuard::begin().expect("first picker");
        let dispatch = DispatchGuard::begin(7, "clay.light").expect("first snip");
        for _ in 0..20 {
            assert!(PickerGuard::begin().is_none());
            assert!(DispatchGuard::begin(7, "clay.dark").is_none());
        }
        assert!(DispatchGuard::begin(20, "show").is_some());
        dispatch.failed();
        assert!(DispatchGuard::begin(7, "clay.light").is_none());
        drop((picker, dispatch));
        assert!(DispatchGuard::begin(7, "clay.light").is_some());
        assert!(PickerGuard::begin().is_some());
        assert!(DispatchGuard::begin(7, "clay.dark").is_some());
    }

    #[test]
    fn launch_guards_reentrancy_and_resets_workspace_confirm() {
        let src = include_str!("launch.rs");
        let code = src.split("#[cfg(test)]").next().unwrap_or(src);
        assert!(
            code.contains("try_begin_picker"),
            "pick_file must guard against 20x concurrent file dialog reentrancy"
        );
        assert!(
            code.contains("try_begin_dispatch"),
            "Launch::Send/SendThenShow must guard against 20x burst/in-flight IPC reentrancy"
        );
        let cancel_block = code
            .split("\"ws-cancel\"")
            .nth(1)
            .and_then(|s| s.split("\"ws-restore\"").next())
            .unwrap_or("");
        assert!(
            cancel_block.contains("confirm_save = false"),
            "ws-cancel must reset confirm_save"
        );
    }

    #[test]
    fn launch_gate_absorbs_20_rapid_clicks_without_blocking_other_tools() {
        use super::{LaunchGate, BURST_COOLDOWN_MS};
        use std::time::{Duration, Instant};

        let mut gate = LaunchGate::default();
        let t0 = Instant::now();

        // 20 rapid clicks on file-picker tool -> only 1 dialog opens until closed.
        let picker_accepted: usize = (0..20).filter(|_| gate.try_begin_picker()).count();
        assert_eq!(picker_accepted, 1);
        gate.end_picker();
        assert!(gate.try_begin_picker());
        gate.end_picker();

        // 20 rapid clicks on same IPC tool while in-flight -> only 1 dispatch.
        let ipc_accepted: usize = (0..20)
            .filter(|_| gate.try_begin_dispatch(7, "clay.light", t0))
            .count();
        assert_eq!(ipc_accepted, 1);

        // Different tool dispatches immediately even while tool 7 is in flight.
        assert!(gate.try_begin_dispatch(20, "show", t0));
        gate.end_dispatch(20);

        // Fast completion within burst cooldown still suppresses duplicate payload.
        gate.end_dispatch(7);
        assert!(!gate.try_begin_dispatch(7, "clay.light", t0 + Duration::from_millis(20)));
        // Different explicit payload (e.g. theme changed) or post-cooldown succeeds.
        assert!(gate.try_begin_dispatch(7, "blue.dark", t0 + Duration::from_millis(20)));
        gate.end_dispatch(7);
        assert!(gate.try_begin_dispatch(
            7,
            "blue.dark",
            t0 + Duration::from_millis(BURST_COOLDOWN_MS + 30)
        ));
        gate.end_dispatch(7);
    }

    #[test]
    fn workspace_slot_header_detects_saved_window_count() {
        let dir = crate::test_temp_dir().join(format!("ws_slot_{}", std::process::id()));
        let ws = dir.join("workspaces");
        std::fs::create_dir_all(&ws).unwrap();
        let mut bytes = Vec::new();
        bytes.extend_from_slice(b"CWS1");
        bytes.extend_from_slice(&4u32.to_le_bytes());
        std::fs::write(ws.join("slot-2.cws"), &bytes).unwrap();
        std::fs::write(ws.join("slot-3.cws"), b"BAD!").unwrap();
        assert_eq!(super::workspace_slot_window_count(&dir, 1), None);
        assert_eq!(super::workspace_slot_window_count(&dir, 2), Some(4));
        assert_eq!(super::workspace_slot_window_count(&dir, 3), None);
        let _ = std::fs::remove_dir_all(&dir);
    }
}
