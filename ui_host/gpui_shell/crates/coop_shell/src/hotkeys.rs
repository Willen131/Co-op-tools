// Purpose: Convert shell shortcuts to the host's live hotkeys.ini overrides.
// Entry: render, import.
// Scope: Global bindings from apps/coop_tools_host/hotkeys.cpp.
// Ownership: Preserve unrelated sections and unrecognized settings.
// Thread: Settings load and explicit save on UI thread.
// Failure: Reject conflicts and overrides the host would silently ignore.

use crate::settings_store::SettingsSnapshot;
use std::io;

pub const REVERSE: &str = "dialog_jump.reverse";
pub const AUDIO: &str = "audio_clean_paste.audio";
pub(crate) const SECTIONS: [&str; 34] = [
    "content_search",
    "launcher",
    "quick_look",
    "cli_mcp",
    "annotation",
    "scroll_capture",
    "pin_groups",
    "translate",
    "recorder",
    "auto_zoom",
    "keycast",
    "mouse_gesture",
    "lua_automation",
    "text_expander",
    "keyboard_remap",
    "snap_zones",
    "workspaces",
    "alt_tab",
    "photo_viewer",
    "file_locksmith",
    "todo_sync",
    "port_process_killer",
    "awake_night_dimmer",
    AUDIO,
    "snip",
    "pin",
    "file_search",
    "clipboard",
    "ocr",
    "dialog_jump",
    REVERSE,
    "color_picker",
    "audio_clean_paste",
    "spotlight",
];
const MODS: [(&str, u8); 4] = [("Alt", 1), ("Ctrl", 2), ("Shift", 4), ("Win", 8)];

fn invalid(section: &str) -> io::Error {
    io::Error::new(
        io::ErrorKind::InvalidInput,
        format!("无效或冲突的热键 · {section}"),
    )
}
const DOUBLE: [(u8, &str); 4] = [(17,"Ctrl"), (16,"Shift"), (18,"Alt"), (91,"Win")];
const SPECIAL: &[(u8, &str)] = &[
    (32, "Space"),
    (37, "Left"),
    (38, "Up"),
    (39, "Right"),
    (40, "Down"),
    (9, "Tab"),
    (186, ";"),
    (187, "="),
    (188, ","),
    (189, "-"),
    (190, "."),
    (191, "/"),
    (192, "Backtick"),
    (219, "["),
    (220, "Backslash"),
    (221, "]"),
    (222, "'"),
];
pub(crate) fn key_name(key: u8) -> String {
    if (112..=135).contains(&key) { return format!("F{}", key - 111); }
    SPECIAL.iter().find(|p| p.0 == key).map(|p| p.1.to_owned()).unwrap_or_else(|| (key as char).to_string())
}
fn valid(key: u8, mods: u8) -> bool {
    ((112..=135).contains(&key) || ((key.is_ascii_uppercase() || key.is_ascii_digit() ||
        SPECIAL.iter().any(|p| p.0 == key)) && mods & 11 != 0)) && mods < 16 && !(mods == 8 && key == b'L')
}
pub(crate) fn binding(section: &str, keys: &[String]) -> io::Result<(u8, u8)> {
    if keys.len() == 2 && keys[0].trim().eq_ignore_ascii_case(keys[1].trim()) {
        if let Some(&(vk, _)) = DOUBLE.iter().find(|p| p.1.eq_ignore_ascii_case(keys[0].trim())) {
            return Ok((vk, 0));
        }
    }
    let (mut key, mut mods) = (0, 0);
    for part in keys {
        let part = part.trim();
        if let Some(&(_, flag)) = MODS
            .iter()
            .find(|(name, _)| name.eq_ignore_ascii_case(part))
        {
            if mods & flag != 0 {
                return Err(invalid(section));
            }
            mods |= flag;
        } else if key == 0 && SPECIAL.iter().any(|p| p.1.eq_ignore_ascii_case(part)) {
            key = SPECIAL.iter().find(|p| p.1.eq_ignore_ascii_case(part)).unwrap().0;
        } else if key == 0 && part.to_ascii_uppercase().starts_with('F') && part.len() > 1 {
            key = part[1..].parse::<u8>().ok().filter(|n| (1..=24).contains(n)).ok_or_else(|| invalid(section))? + 111;
        } else if part.len() == 1 && key == 0 {
            key = part.as_bytes()[0].to_ascii_uppercase();
        } else {
            return Err(invalid(section));
        }
    }
    valid(key, mods)
        .then_some((key, mods))
        .ok_or_else(|| invalid(section))
}

// Compare reported chords by virtual key and modifier mask. Bare Space is
// Quick Look's built-in shortcut, never a valid general-purpose override.
pub(crate) fn chord(keys: &[String]) -> Option<(u8, u8)> {
    match keys {
        [] => None,
        [single] if single.trim().eq_ignore_ascii_case("Space") => Some((32, 0)),
        _ => binding("", keys).ok(),
    }
}

pub(crate) fn key_parts(key: u8, mods: u8) -> Vec<String> {
    if let Some(&(_, label)) = DOUBLE.iter().find(|p| p.0 == key && mods == 0) {
        return vec![label.into(), label.into()];
    }
    let mut parts: Vec<_> = MODS
        .iter()
        .filter(|(_, flag)| mods & flag != 0)
        .map(|(s, _)| s.to_string())
        .collect();
    parts.push(key_name(key));
    parts
}

fn section(line: &str) -> Option<String> {
    let header = line.trim().strip_prefix('[')?;
    Some(header.split_once(']').map_or("", |(name, _)| name).trim().to_ascii_lowercase())
}

// Match the host's first-value-wins INI parser, including quoted hex VKs.
fn ini_number(value: &str) -> u32 {
    let value = value.strip_prefix('"').and_then(|v| v.strip_suffix('"')).unwrap_or(value).trim();
    let hex = value.strip_prefix("0x").or_else(|| value.strip_prefix("0X"));
    let (digits, radix) = hex.map_or((value, 10), |digits| (digits, 16));
    let end = digits.find(|c: char| !c.is_digit(radix)).unwrap_or(digits.len());
    u32::from_str_radix(&digits[..end], radix).unwrap_or(0)
}

pub fn import(snapshot: &mut SettingsSnapshot, text: &str) -> Vec<String> {
    let mut disabled = Vec::new();
    let mut current = String::new();
    let mut sections = std::collections::HashMap::<String, [Option<u32>; 3]>::new();
    for line in text.trim_start_matches('\u{feff}').lines() {
        if let Some(name) = section(line) {
            current = name;
            continue;
        }
        if !SECTIONS.contains(&current.as_str()) {
            continue;
        }
        if let Some((key, value)) = line.split_once('=') {
            if let Some(i) = ["enabled", "key", "mods"]
                .iter()
                .position(|k| k.eq_ignore_ascii_case(key.trim()))
            {
                if !value.trim().is_empty() {
                    sections.entry(current.clone()).or_default()[i].get_or_insert_with(|| ini_number(value.trim()));
                }
            }
        }
    }
    for (name, [enabled, key, mods]) in sections {
        if name == "ocr" && enabled == Some(0) && key.unwrap_or(0) == 0 {
            snapshot.hotkeys.entry(name.clone()).or_default();
        }
        if let Some(n) = enabled {
            if n == 0 { disabled.push(name.clone()); }
            snapshot.enabled_tools.insert(name.clone(), n != 0);
        }
        if let (Some(key), Ok(mods)) = (key.and_then(|k| u8::try_from(k).ok()), u8::try_from(mods.unwrap_or(0))) {
            // A modifier mask has no display order. Keep the saved order
            // when this is the same binding (e.g. Ctrl+Alt+M on restore).
            if snapshot.hotkeys.get(&name).and_then(|keys| binding(&name, keys).ok())
                == Some((key, mods))
            {
                continue;
            }
            if valid(key, mods) || (mods == 0 && DOUBLE.iter().any(|p| p.0 == key)) {
                snapshot.hotkeys.insert(name, key_parts(key, mods));
            }
        }
    }
    disabled
}

pub fn render(snapshot: &SettingsSnapshot, existing: &str) -> io::Result<String> {
    if let Some(conflict) = snapshot.detect_hotkey_conflicts().first() {
        return Err(invalid(&conflict.tool_keys[0]));
    }
    render_sections(snapshot, existing)
}

pub(crate) fn render_repair(
    snapshot: &SettingsSnapshot,
    existing: &str,
    before: &SettingsSnapshot,
    committed: &SettingsSnapshot,
) -> io::Result<String> {
    // Compare (chord, tool) pairs. A three-way collision can shrink to two,
    // but moving the group or replacing one member creates a new collision.
    let participants = |settings: &SettingsSnapshot| {
        let mut pairs = std::collections::BTreeSet::new();
        for group in settings.detect_hotkey_conflicts() {
            for name in group.tool_keys {
                pairs.insert((group.normalized.clone(), name));
            }
        }
        pairs
    };
    let remaining = participants(snapshot);
    for baseline in [before, committed] {
        let original = participants(baseline);
        if remaining.len() >= original.len() || !remaining.is_subset(&original) {
            return Err(invalid("hotkeys"));
        }
    }
    render_sections(snapshot, existing)
}

fn render_sections(snapshot: &SettingsSnapshot, existing: &str) -> io::Result<String> {
    let mut output = String::new();
    let mut current = String::new();
    let mut extras = std::collections::HashMap::<String, String>::new();
    for line in existing.trim_start_matches('\u{feff}').lines() {
        let header = section(line);
        if let Some(name) = &header {
            current = name.clone();
        }
        if SECTIONS.contains(&current.as_str()) {
            if header.is_some()
                || line.split_once('=').is_some_and(|(k, _)| {
                    ["enabled", "key", "mods"]
                        .iter()
                        .any(|name| name.eq_ignore_ascii_case(k.trim()))
                })
            {
                continue;
            }
            extras
                .entry(current.clone())
                .or_default()
                .push_str(&format!("{line}\r\n"));
        } else {
            output.push_str(line);
            output.push_str("\r\n");
        }
    }
    for name in SECTIONS {
        let keys = snapshot.intended_shortcut_for(name);
        let enabled = snapshot.shortcut_enabled(name) && !keys.is_empty();
        output.push_str(&format!("[{name}]\r\nenabled={}\r\n", u8::from(enabled)));
        if let Some(extra) = extras.get(name) {
            output.push_str(extra);
        }
        if !enabled {
            continue;
        }
        if name == "snip" && keys == ["F1"] || name == "pin" && keys == ["F3"] ||
           name == "file_search" && keys == ["Alt", "Space"] {
            continue;
        }
        match name {
            "spotlight" if keys == ["Ctrl", "Ctrl"] => continue,
            "quick_look" if keys == ["Space"] => continue,
            _ => {}
        }
        let (key, mods) = binding(name, &keys)?;
        output.push_str(&format!("key={key}\r\nmods={mods}\r\n"));
    }
    Ok(output)
}

#[test]
fn host_ini() {
    let mut snapshot = SettingsSnapshot::default();
    let existing = "[other]\r\nkey=77\r\n[clipboard]\r\nmods=3\r\nkey=66\r\ncustom=1\r\n";
    import(&mut snapshot, existing);
    assert_eq!(
        snapshot.intended_shortcut_for("clipboard"),
        ["Alt", "Ctrl", "B"]
    );
    let text = render(&snapshot, existing).unwrap();
    assert!(text.contains("[clipboard]\r\nenabled=1\r\ncustom=1\r\nkey=66\r\nmods=3"));
    assert!(text.contains("[dialog_jump.reverse]\r\nenabled=1\r\nkey=71\r\nmods=6"));
    assert!(text.contains("[other]\r\nkey=77"));
    assert!(text.contains("[spotlight]\r\nenabled=0"));
    assert_eq!(render(&snapshot, &text).unwrap(), text);
    for (key, vk) in [("2",50), ("F24",135), ("Space",32), ("Left",37), (";",186)] {
        assert_eq!(binding("clipboard", &["Alt".into(), key.into()]).unwrap(), (vk, 1));
        assert_eq!(key_name(vk), key);
    }
    for (vk, label) in DOUBLE {
        assert_eq!(binding("keycast", &[label.into(),label.into()]).unwrap(), (vk,0));
    }
    for bad in [["Win", "L"], ["Shift", "A"], ["Alt", "F25"], ["Ctrl", "G"]] {
        snapshot.set_shortcut("clipboard", bad.map(String::from).to_vec());
        assert!(render(&snapshot, "").is_err());
    }
}
