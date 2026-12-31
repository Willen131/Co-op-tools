// Purpose: Root module for GPUI shell views and frozen N-04/N-05 subview integration hooks.
// Entry: AuxiliarySurfaceKind, SharedShellContext, AuxiliarySurfaceView, localized_tool_* helpers.
// Scope: L5 ui_host/gpui_shell/crates/coop_shell/src/views (N-03 owned core views + N-04/05 contract).
// Ownership: N-03 owns mod/nav/home/module_pages/settings; N-04/05 mount auxiliary views per views.md.
// Thread: UI-Thread GPUI views; SharedShellContext is Clone+Send+Sync ready.
// Failure: All localization helpers gracefully fall back to built-in Chinese/English labels.

pub mod clipboard;
pub mod home;
mod hotkey_conflicts;
pub mod module_pages;
pub mod nav;
pub mod ocr;
pub use crate::focus_dismiss::{
    dismiss_surface_group, notify_group_transition, set_surface_pinned, DismissGroup,
};
pub use crate::standby::{dismiss, install_close_handler, prepare_window, reveal};
pub mod quicklook;
pub mod search;
pub mod settings;
pub mod settings_keycast;
pub mod settings_sections;
pub mod superpanel;
pub mod todo;
pub mod translator;
pub mod tray;

pub type SurfaceOpener = fn(SharedShellContext, &mut gpui_kit::App);

use std::sync::Arc;

use gpui_kit::{Context, Render};

use crate::catalog::ToolDescriptor;
use crate::i18n::I18nCatalog;
use crate::kernel_ipc::KernelIpcClient;
use crate::settings_store::SettingsSnapshot;
use crate::theme::{ColorSchemeMode, CoopThemeTokens, ThemeVariant};

/// Auxiliary window kinds shared by command-line and host event routing.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum AuxiliarySurfaceKind {
    // N-04 owned
    OmniSearch,
    Ocr,
    QuickLook,
    TrayBento,
    // N-05 owned
    ClipboardDrawer,
    SuperPanel,
    TodoWindow,
    TranslatorWindow,
}

impl AuxiliarySurfaceKind {
    pub fn parse(name: &str) -> Option<Self> {
        [
            Self::OmniSearch,
            Self::Ocr,
            Self::QuickLook,
            Self::TrayBento,
            Self::ClipboardDrawer,
            Self::SuperPanel,
            Self::TodoWindow,
            Self::TranslatorWindow,
        ]
        .into_iter()
        .find(|s| s.id() == name)
    }

    pub fn opener(self) -> Option<SurfaceOpener> {
        Some(match self {
            Self::OmniSearch => search::open_search,
            Self::Ocr => |ctx, cx| ocr::open_ocr(ctx, None, cx),
            Self::QuickLook => quicklook::open_quicklook,
            Self::TrayBento => tray::open_tray,
            Self::ClipboardDrawer => clipboard::open_clipboard,
            Self::SuperPanel => superpanel::open_superpanel,
            Self::TodoWindow => todo::open_todo,
            Self::TranslatorWindow => translator::open_translator,
        })
    }

    /// GPUI Kit wraps all application views in Root. Identify the content, not the wrapper.
    pub fn window(self, cx: &gpui_kit::App) -> Option<gpui_kit::AnyWindowHandle> {
        use std::any::TypeId;
        let expected = match self {
            Self::Ocr => TypeId::of::<ocr::OcrView>(),
            Self::OmniSearch => TypeId::of::<search::OmniSearchView>(),
            Self::QuickLook => TypeId::of::<quicklook::QuickLookView>(),
            Self::TrayBento => TypeId::of::<tray::TrayBentoView>(),
            Self::ClipboardDrawer => TypeId::of::<clipboard::ClipboardDrawerView>(),
            Self::SuperPanel => TypeId::of::<superpanel::SuperPanelView>(),
            Self::TodoWindow => TypeId::of::<todo::TodoWindowView>(),
            Self::TranslatorWindow => TypeId::of::<translator::TranslatorWindowView>(),
        };
        cx.windows().into_iter().find(|handle| {
            handle
                .read::<gpui_kit::base::Root, _, _>(cx, |root, cx| {
                    root.read(cx).view().entity_type() == expected
                })
                .unwrap_or(false)
        })
    }

    pub fn show(self, ctx: SharedShellContext, cx: &mut gpui_kit::App) {
        crate::focus_dismiss::route_surface_show(self, ctx, cx);
    }

    pub(crate) fn open_direct(self, ctx: SharedShellContext, cx: &mut gpui_kit::App) {
        // Openers own their single-instance reuse logic, including clipboard's no-activate style.
        let reused = matches!(self, Self::TrayBento) && activate::<tray::TrayBentoView>(&ctx, cx);
        if !reused {
            self.opener().expect("all surfaces are mounted")(ctx, cx);
        }
    }

    pub fn id(self) -> &'static str {
        match self {
            Self::OmniSearch => "search",
            Self::Ocr => "ocr",
            Self::QuickLook => "quicklook",
            Self::TrayBento => "tray",
            Self::ClipboardDrawer => "clipboard",
            Self::SuperPanel => "superpanel",
            Self::TodoWindow => "todo",
            Self::TranslatorWindow => "translator",
        }
    }
}

pub(crate) fn activate<V: AuxiliarySurfaceView>(
    ctx: &SharedShellContext,
    cx: &mut gpui_kit::App,
) -> bool {
    let Some(handle) = V::surface_kind().window(cx) else {
        return false;
    };
    if ctx.prewarming {
        return true;
    }
    handle
        .update(cx, |root, window, cx| {
            let Ok(root) = root.downcast::<gpui_kit::base::Root>() else {
                return false;
            };
            let Ok(view) = root.read(cx).view().clone().downcast::<V>() else {
                return false;
            };
            view.update(cx, |view, cx| {
                view.apply_context(ctx, cx);
                view.on_activate(window, cx);
            });
            reveal(window, cx, true);
            true
        })
        .unwrap_or(false)
}

/// Shared context passed from the shell host into N-04/N-05 auxiliary surface views.
#[derive(Clone)]
pub struct SharedShellContext {
    pub prewarming: bool,
    pub data_dir: std::path::PathBuf,
    pub ipc: Arc<KernelIpcClient>,
    pub i18n: Arc<I18nCatalog>,
    pub variant: ThemeVariant,
    pub color_mode: ColorSchemeMode,
    pub system_dark: bool,
    pub reduced_motion: bool,
    pub settings: SettingsSnapshot,
}

impl SharedShellContext {
    pub fn tokens(&self) -> CoopThemeTokens {
        CoopThemeTokens::resolve(self.variant, self.color_mode, self.system_dark)
    }
}

/// Contract trait for N-04 and N-05 auxiliary views to receive live theme/i18n/IPC updates.
pub trait AuxiliarySurfaceView: Render + Sized {
    fn surface_kind() -> AuxiliarySurfaceKind;
    fn apply_context(&mut self, ctx: &SharedShellContext, cx: &mut Context<Self>);
    fn on_activate(&mut self, _window: &mut gpui_kit::Window, _cx: &mut Context<Self>) {}
}

pub fn localized_tool_name(tool: &ToolDescriptor, i18n: &I18nCatalog) -> String {
    if i18n.code() == "zh" {
        return tool.name_zh.to_string();
    }
    if i18n.code() == "en" {
        return tool.name_en.to_string();
    }
    i18n.tr(tool.i18n_name_key, tool.name_en)
}

pub fn localized_action_label(tool: &ToolDescriptor, i18n: &I18nCatalog) -> String {
    let fallback = if i18n.code().starts_with("zh") {
        tool.action_label_zh
    } else {
        tool.name_en
    };
    i18n.tr(tool.action_label_i18n, fallback)
}

// These fields describe only the currently mounted page. They are discarded on navigation.
#[derive(Default)]
pub(crate) struct PageState {
    heroes: [home::HeroMotion; 2],
    active_tool: usize,
    preview_step: usize,
    pub(crate) language_menu: bool,
    pub(crate) keycast: settings_keycast::KeycastUiState,
}
