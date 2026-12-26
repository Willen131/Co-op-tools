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

use crate::theme::CoopThemeTokens;

pub(crate) enum Edit {
    Focus,
    Changed(String),
    Submit,
}

enum Editor {
    Single(Entity<InputState>),
    Multiple(Entity<TextareaState>),
}

pub(crate) struct Field {
    editor: Editor,
    _subscription: Subscription,
}

impl Field {
    pub(crate) fn new<T: 'static>(
        placeholder: impl Into<SharedString>,
        rows: usize,
        window: &mut Window,
        cx: &mut Context<T>,
        on_edit: impl Fn(&mut T, Edit, &mut Window, &mut Context<T>) + 'static,
    ) -> Self {
        macro_rules! bind {
            ($variant:ident, $entity:expr) => {{
                let entity = $entity;
                let subscription = cx.subscribe_in(&entity, window, move |view, state, ev: &InputEvent, window, cx| {
                    let input = state.read(cx);
                    let edit = match ev {
                        InputEvent::Change if !input.is_composing() => Edit::Changed(input.value().to_string()),
                        InputEvent::PressEnter { .. } if rows == 1 && !input.is_composing() => Edit::Submit,
                        InputEvent::Focus => Edit::Focus,
                        _ => return,
                    };
                    on_edit(view, edit, window, cx);
                    cx.notify();
                });
                Self {
                    editor: Editor::$variant(entity),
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
    pub(crate) fn sync(&self, value: &str, window: &mut Window, cx: &mut App) {
        macro_rules! reconcile {
            ($state:ident) => {
                if !$state.read(cx).is_composing() && $state.read(cx).value().as_ref() != value {
                    $state.update(cx, |state, cx| state.set_value(value.to_owned(), window, cx));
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
