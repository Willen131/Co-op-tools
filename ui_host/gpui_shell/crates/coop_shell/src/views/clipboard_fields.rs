// Purpose: IME-backed text fields and shared caption button for auxiliary views.
// Entry: Field::new, Field::sync, Field::element, close_button.
// Scope: GPUI auxiliary windows only. Single-line input and multiline editing.
// Ownership: Each view owns its fields and their event subscriptions.
// Thread: All field updates run on the GPUI window thread.
// Failure: Suppress submit during composition and never overwrite marked text.

use gpui_kit::{
    component::input::{Input, InputEvent, InputState, Textarea, TextareaState},
    px, AnyElement, App, AppContext as _, Context, Entity, IntoElement, SharedString, Styled as _, Subscription, Window,
};

use crate::i18n::I18nCatalog;
use crate::theme::CoopThemeTokens;

fn settle_blur_composition<E: gpui_kit::EntityInputHandler + gpui_kit::Focusable + 'static>(
    state: &Entity<E>,
    composing: bool,
    window: &mut Window,
    cx: &mut App,
) {
    use gpui_kit::Focusable as _;
    if !composing || state.focus_handle(cx).is_focused(window) {
        return;
    }
    if crate::standby::is_hidden(window.window_handle().window_id(), cx) {
        state.update(cx, |s, cx| {
            gpui_kit::EntityInputHandler::replace_and_mark_text_in_range(s, None, "", None, window, cx);
        });
    } else {
        state.update(cx, |s, cx| {
            gpui_kit::EntityInputHandler::unmark_text(s, window, cx);
        });
    }
}

pub(crate) fn handle_input_blur(state: &Entity<InputState>, window: &mut Window, cx: &mut App) {
    let composing = state.read(cx).is_composing();
    settle_blur_composition(state, composing, window, cx);
}

pub(crate) fn clear_input_composition(
    state: &Entity<InputState>,
    committed: &str,
    window: &mut Window,
    cx: &mut App,
) {
    if state.read(cx).is_composing() {
        state.update(cx, |s, cx| s.set_value(committed.to_owned(), window, cx));
    }
}

pub(crate) enum Edit {
    Focus,
    Changed(String),
    Submit,
}

enum Editor {
    Single(Entity<InputState>),
    Multiple(Entity<TextareaState>),
}

// Keep the translation recipe, not just the string from window creation.
struct LocalizedPlaceholder {
    code: &'static str,
    resolve: fn(&I18nCatalog) -> SharedString,
}

impl LocalizedPlaceholder {
    fn new(i18n: &I18nCatalog, resolve: fn(&I18nCatalog) -> SharedString) -> (Self, SharedString) {
        (Self { code: i18n.code(), resolve }, resolve(i18n))
    }

    fn on_locale(&mut self, i18n: &I18nCatalog) -> Option<SharedString> {
        if self.code == i18n.code() {
            return None;
        }
        self.code = i18n.code();
        Some((self.resolve)(i18n))
    }
}

pub(crate) struct Field {
    editor: Editor,
    placeholder: LocalizedPlaceholder,
    _subscription: Subscription,
}

impl Field {
    pub(crate) fn is_focused(&self, window: &Window, cx: &App) -> bool {
        use gpui_kit::Focusable as _;
        match &self.editor {
            Editor::Single(state) => state.focus_handle(cx).is_focused(window),
            Editor::Multiple(state) => state.focus_handle(cx).is_focused(window),
        }
    }

    pub(crate) fn new<T: 'static>(
        i18n: &I18nCatalog,
        resolve: fn(&I18nCatalog) -> SharedString,
        rows: usize,
        window: &mut Window,
        cx: &mut Context<T>,
        on_edit: impl Fn(&mut T, Edit, &mut Window, &mut Context<T>) + 'static,
    ) -> Self {
        let (localized, placeholder) = LocalizedPlaceholder::new(i18n, resolve);
        macro_rules! bind {
            ($variant:ident, $entity:expr) => {{
                let entity = $entity;
                let subscription = cx.subscribe_in(&entity, window, move |view, state, ev: &InputEvent, window, cx| {
                    let composing = state.read(cx).is_composing();
                    let edit = match ev {
                        InputEvent::Change if !composing => Edit::Changed(state.read(cx).value().to_string()),
                        InputEvent::PressEnter { .. } if rows == 1 && !composing => Edit::Submit,
                        InputEvent::Focus => Edit::Focus,
                        InputEvent::Blur => {
                            settle_blur_composition(state, composing, window, cx);
                            return;
                        }
                        _ => return,
                    };
                    on_edit(view, edit, window, cx);
                    cx.notify();
                });
                Self {
                    editor: Editor::$variant(entity),
                    placeholder: localized,
                    _subscription: subscription,
                }
            }};
        }
        if rows == 1 {
            bind!(
                Single,
                cx.new(|cx| InputState::new(window, cx).placeholder(placeholder))
            )
        } else {
            bind!(
                Multiple,
                cx.new(|cx| TextareaState::new(window, cx).rows(rows).placeholder(placeholder))
            )
        }
    }

    // Reconcile host replies, resets and tab switches without resetting the
    // selection, undo history or marked text on ordinary render passes.
    pub(crate) fn sync(&mut self, value: &str, i18n: &I18nCatalog, window: &mut Window, cx: &mut App) {
        let placeholder = self.placeholder.on_locale(i18n);
        let focused = self.is_focused(window, cx);
        macro_rules! reconcile {
            ($state:ident) => {
                {
                    let input = $state.read(cx);
                    let stale_ime = input.is_composing() && !focused;
                    let changed = stale_ime || (!input.is_composing() && input.value().as_ref() != value);
                    if changed || placeholder.is_some() {
                        $state.update(cx, |state, cx| {
                            if let Some(hint) = placeholder {
                                state.set_placeholder(hint, window, cx);
                            }
                            if changed {
                                state.set_value(value.to_owned(), window, cx);
                            }
                        });
                    }
                }
            };
        }
        match &self.editor {
            Editor::Single(state) => reconcile!(state),
            Editor::Multiple(state) => reconcile!(state),
        }
    }

    pub(crate) fn composing(&self, cx: &App) -> bool {
        match &self.editor {
            Editor::Single(state) => state.read(cx).is_composing(),
            Editor::Multiple(state) => state.read(cx).is_composing(),
        }
    }

    pub(crate) fn clear_composition(&self, committed: &str, window: &mut Window, cx: &mut App) {
        macro_rules! clear {
            ($state:ident) => {
                if $state.read(cx).is_composing() {
                    $state.update(cx, |state, cx| state.set_value(committed.to_owned(), window, cx));
                }
            };
        }
        match &self.editor {
            Editor::Single(state) => clear!(state),
            Editor::Multiple(state) => clear!(state),
        }
    }

    pub(crate) fn focus(&self, window: &mut Window, cx: &mut App) {
        match &self.editor {
            Editor::Single(state) => state.update(cx, |state, cx| state.focus(window, cx)),
            Editor::Multiple(state) => state.update(cx, |state, cx| state.focus(window, cx)),
        }
    }

    pub(crate) fn element(&self, tokens: &CoopThemeTokens) -> AnyElement {
        match &self.editor {
            Editor::Single(state) => Input::new(state)
                .appearance(false)
                .bordered(false)
                .focus_bordered(false)
                .text_size(px(13.))
                .text_color(tokens.text)
                .into_any_element(),
            Editor::Multiple(state) => Textarea::new(state)
                .appearance(false)
                .bordered(false)
                .h(gpui_kit::relative(1.))
                .text_size(px(13.))
                .text_color(tokens.text)
                .into_any_element(),
        }
    }
}

pub(crate) fn close_button(id: &'static str, tokens: &CoopThemeTokens) -> gpui_kit::Stateful<gpui_kit::Div> {
    use gpui_kit::component::{Icon, IconName, Sizable as _};
    use gpui_kit::{InteractiveElement as _, ParentElement as _, StatefulInteractiveElement as _};
    let ink = tokens.text;
    gpui_kit::div()
        .id(id)
        .tab_index(0)
        .cursor_pointer()
        .flex()
        .items_center()
        .justify_center()
        .w(px(46.))
        .h(px(44.))
        .flex_shrink_0()
        .text_color(ink)
        .focus_visible(move |s| s.bg(gpui_kit::rgb(0xC42B1C)).text_color(gpui_kit::rgb(0xffffff)))
        .hover(|s| s.bg(gpui_kit::rgb(0xC42B1C)).text_color(gpui_kit::rgb(0xffffff)))
        .active(|s| s.bg(gpui_kit::rgb(0xa52217)).text_color(gpui_kit::rgb(0xffffff)))
        .child(Icon::new(IconName::WindowClose).small())
}

#[cfg(test)]
mod live_placeholder_tests {
    use super::*;

    #[test]
    fn live_locale_resolves_once_per_language_switch() {
        use std::sync::atomic::{AtomicUsize, Ordering};
        static LOOKUPS: AtomicUsize = AtomicUsize::new(0);
        fn hint(i18n: &I18nCatalog) -> SharedString {
            LOOKUPS.fetch_add(1, Ordering::Relaxed);
            i18n.code().into()
        }
        let zh = I18nCatalog::load("zh");
        let ar = zh.switch("ar");
        let de = ar.switch("de");
        let (mut binding, initial) = LocalizedPlaceholder::new(&zh, hint);
        assert_eq!(initial, SharedString::from("zh"));
        assert_eq!(binding.on_locale(&zh), None);
        assert_eq!(binding.on_locale(&ar), Some(SharedString::from("ar")));
        assert_eq!(binding.on_locale(&ar), None);
        assert_eq!(binding.on_locale(&de), Some(SharedString::from("de")));
        assert_eq!(binding.on_locale(&de), None);
        assert_eq!(binding.on_locale(&zh), Some(SharedString::from("zh")));
        assert_eq!(binding.on_locale(&zh), None);
        assert_eq!(LOOKUPS.load(Ordering::Relaxed), 4);
    }

    #[test]
    fn live_locale_updates_the_existing_native_input() {
        // Headless shell tests don't link the GPUI test platform. Assert the
        // adapter uses the native in-place setter, not a replacement entity.
        let source = include_str!("clipboard_fields.rs").split("#[cfg(test)]").next().unwrap();
        let sync = source.split_once("pub(crate) fn sync(").unwrap().1;
        let sync = sync.split_once("pub(crate) fn composing(").unwrap().0;
        assert!(sync.contains(".set_placeholder("), "changing locale must update the same native input");
        assert!(!sync.contains("cx.new("), "recreating an input loses focus, selection and marked text");
    }

    #[test]
    fn ime_blur_and_hide_lifecycle_guards_all_inputs() {
        let source = include_str!("clipboard_fields.rs").split("#[cfg(test)]").next().unwrap();
        assert!(source.contains("InputEvent::Blur =>"), "Field must settle IME composition on blur");
        assert!(source.contains("EntityInputHandler::unmark_text"), "visible blur must commit marked text");
        assert!(
            source.contains("EntityInputHandler::replace_and_mark_text_in_range(s, None, \"\", None"),
            "hidden blur must cancel preedit without emitting Change"
        );
        let sync = source.split_once("pub(crate) fn sync(").unwrap().1;
        let sync = sync.split_once("pub(crate) fn composing(").unwrap().0;
        assert!(sync.contains("input.is_composing() && !focused"), "unfocused stale IME must reconcile cleanly");
        for (name, view_src) in [
            ("search.rs", include_str!("search.rs")),
            ("shell_view.rs", include_str!("../shell_view.rs")),
        ] {
            let prod = view_src
                .split("#[cfg(test)]\nmod ")
                .next()
                .unwrap()
                .split("#[cfg(test)]\r\nmod ")
                .next()
                .unwrap()
                .split("#[cfg(test)]\n#[path")
                .next()
                .unwrap()
                .split("#[cfg(test)]\r\n#[path")
                .next()
                .unwrap();
            assert!(prod.contains("handle_input_blur"), "{name} must settle IME composition on blur");
            assert!(prod.contains("clear_input_composition"), "{name} must clear IME composition on hide/close");
        }
    }
}
