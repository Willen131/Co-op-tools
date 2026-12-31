// Purpose: Classify Win32 key messages before GPUI accelerator dispatch.
// Entry: Both the outer and nested Windows message pumps use this decision.
// Scope: Message metadata only; leave the actual MSG intact for TranslateMessage.
// Ownership: GPUI owns ordinary keydown accelerators; Windows owns native translation.
// Thread: Pure classification on the dispatcher's thread, with no keyboard API calls.
// Failure: Non-keydown messages follow the normal Windows message path.

use windows::Win32::UI::{
    Input::KeyboardAndMouse::{VIRTUAL_KEY, VK_PACKET, VK_PROCESSKEY},
    WindowsAndMessaging::{MSG, WM_KEYDOWN, WM_SYSKEYDOWN, WM_CHAR, WM_SYSCHAR},
};

pub(crate) fn native_translation(key: VIRTUAL_KEY) -> bool {
    matches!(key, VK_PROCESSKEY | VK_PACKET)
}

pub(super) fn accelerator_candidate(msg: &MSG) -> bool {
    matches!(msg.message, WM_KEYDOWN | WM_SYSKEYDOWN)
        && !native_translation(VIRTUAL_KEY(msg.wParam.0 as u16))
}

/// Diagnostic category only: never return or persist a key value or text.
pub(crate) fn route_category(msg: &MSG) -> Option<&'static str> {
    match msg.message {
        WM_KEYDOWN | WM_SYSKEYDOWN => match VIRTUAL_KEY(msg.wParam.0 as u16) {
            VK_PROCESSKEY => Some("processkey"),
            VK_PACKET => Some("packet"),
            _ => Some("ordinary-down"),
        },
        WM_CHAR | WM_SYSCHAR => Some("char"),
        _ => None,
    }
}

#[cfg(test)]
mod c22_ime_key {
    use super::*;
    use windows::Win32::{
        Foundation::{LPARAM, WPARAM},
        UI::{
            Input::KeyboardAndMouse::{
                VK_CONTROL, VK_ESCAPE, VK_F1, VK_I, VK_LEFT, VK_N, VK_SPACE,
            },
            WindowsAndMessaging::{WM_CHAR, WM_KEYUP, WM_SYSKEYUP},
        },
    };

    fn key_message(message: u32, key: VIRTUAL_KEY, scan: u8) -> MSG {
        MSG {
            message,
            wParam: WPARAM(usize::from(key.0)),
            lParam: LPARAM((isize::from(scan) << 16) | 1),
            ..Default::default()
        }
    }

    #[test]
    fn native_translation_never_enters_the_app_accelerator() {
        for kind in [WM_KEYDOWN, WM_SYSKEYDOWN] {
            for (key, scan) in [(VK_PROCESSKEY, 0x31), (VK_PROCESSKEY, 0x17),
                                (VK_PROCESSKEY, 0x39), (VK_PACKET, 0x31)] {
                let msg = key_message(kind, key, scan);
                assert!(!accelerator_candidate(&msg),
                        "message={kind:#x} vk={:#x} scan={scan:#x}", key.0);
            }
        }
    }

    #[test]
    fn c32_route_diagnostic_categories_do_not_disclose_printable_values() {
        assert_eq!(route_category(&key_message(WM_KEYDOWN,VK_PROCESSKEY,0x31)),Some("processkey"));
        assert_eq!(route_category(&key_message(WM_SYSKEYDOWN,VK_PACKET,0)),Some("packet"));
        assert_eq!(route_category(&key_message(WM_KEYDOWN,VK_N,0x31)),Some("ordinary-down"));
        assert_eq!(route_category(&key_message(WM_KEYDOWN,VK_I,0x17)),Some("ordinary-down"));
        assert_eq!(route_category(&key_message(WM_CHAR,VK_N,0)),Some("char"));
        assert_eq!(route_category(&key_message(WM_KEYUP,VK_N,0x31)),None);
    }

    #[test]
    fn ordinary_keys_keep_the_existing_message_routes() {
        for (key, scan) in [(VK_N, 0x31), (VK_I, 0x17), (VK_SPACE, 0x39),
                            (VK_ESCAPE, 0x01), (VK_LEFT, 0x4b), (VK_CONTROL, 0x1d),
                            (VK_F1, 0x3b)] {
            for kind in [WM_KEYDOWN, WM_SYSKEYDOWN] {
                assert!(accelerator_candidate(&key_message(kind, key, scan)));
            }
            for kind in [WM_KEYUP, WM_SYSKEYUP, WM_CHAR] {
                assert!(!accelerator_candidate(&key_message(kind, key, scan)));
            }
        }
    }
}
