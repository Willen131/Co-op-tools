// Purpose: Composite GPUI AssetSource loading brand SVG and 24x24 vector icons.
// Entry: CoopAssets, coop_icon(), brand_logo().
// Scope: Loads assets/brand/coop.svg & assets/icons/*.svg from disk with built-in SVG fallback.
// Ownership: L5 ui_host/gpui_shell icon and brand pipeline (zero text pseudo-icons).
// Thread: Send+Sync AssetSource on workers, card image cache on the UI thread.
// Failure: Missing disk file transparently falls back to compiled-in geometric SVG.

use std::borrow::Cow;
use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::{Arc, OnceLock};

use gpui_kit::{
    img, px, AnyElement, AssetSource, Image, ImageFormat, IntoElement as _, ObjectFit, RenderImage,
    Result, SharedString, Styled as _, StyledImage as _, Svg, SvgRenderer,
};
#[cfg(test)]
use gpui_kit::{retain_all, App, ImageCacheProvider, ImageSource, Resource, Window};

#[cfg(test)]
use crate::theme::{CoopThemeTokens, ThemeVariant};

pub const BRAND_SVG_KEY: &str = "brand/coop.svg";
pub const BRAND_BLUE_SVG_KEY: &str = "brand/coop_blue.svg";
pub const BRAND_MARK_SVG_KEY: &str = "brand/coop_mark.svg";

const BRAND_PNG_BYTES: &[u8] = include_bytes!("../../../../../assets/brand/coop_brand_128.png");
const FALLBACK_BRAND_MARK_SVG: &str = include_str!("../../../../../assets/brand/coop_mark.svg");
const ILLUS_FILE_SEARCH_SVG: &str = include_str!("../../../../../assets/illustrations/file_search.svg");
const ILLUS_SNIP_SVG: &str = include_str!("../../../../../assets/illustrations/snip.svg");
const ILLUS_OCR_SVG: &str = include_str!("../../../../../assets/illustrations/ocr.svg");
const ILLUS_COLOR_PICKER_SVG: &str = include_str!("../../../../../assets/illustrations/color_picker.svg");

pub struct CoopAssets {
    asset_roots: Vec<PathBuf>,
    cache: HashMap<String, Vec<u8>>,
}

impl Default for CoopAssets {
    fn default() -> Self {
        Self::new()
    }
}

impl CoopAssets {
    pub fn new() -> Self {
        let mut roots = Vec::new();
        if let Ok(exe) = std::env::current_exe() {
            if let Some(dir) = exe.parent() {
                roots.push(dir.join("assets"));
                for anc in dir.ancestors().take(6) {
                    let cand = anc.join("assets");
                    if cand.is_dir() && !roots.contains(&cand) {
                        roots.push(cand);
                    }
                }
            }
        }
        if let Ok(cwd) = std::env::current_dir() {
            for anc in cwd.ancestors().take(5) {
                let cand = anc.join("assets");
                if cand.is_dir() && !roots.contains(&cand) {
                    roots.push(cand);
                }
            }
        }
        let mut cache = HashMap::new();
        for root in &roots {
            for sub in ["icons", "brand", "illustrations"] {
                let Ok(entries) = std::fs::read_dir(root.join(sub)) else { continue };
                for entry in entries.flatten() {
                    let path = entry.path();
                    if path.extension().and_then(|e| e.to_str()).is_none_or(|e| !e.eq_ignore_ascii_case("svg")) {
                        continue;
                    }
                    let Some(name) = path.file_name().and_then(|n| n.to_str()) else { continue };
                    let key = format!("{sub}/{name}");
                    if cache.contains_key(&key) {
                        continue;
                    }
                    if let Ok(bytes) = std::fs::read(&path) {
                        if !bytes.is_empty() {
                            cache.insert(key, bytes);
                        }
                    }
                }
            }
        }
        let _ = brand_render_image();
        Self { asset_roots: roots, cache }
    }

    fn disk_icon_candidates(icon_file: &str) -> Vec<&'static str> {
        match icon_file {
            "home.svg" => vec!["nav-home.svg"],
            "search.svg" => vec!["tool-omni-search.svg", "nav-search.svg"],
            "scissors.svg" => vec!["tool-snip.svg", "nav-capture.svg"],
            "scroll.svg" => vec!["tool-scroll-capture.svg"],
            "pin.svg" => vec!["tool-pin.svg"],
            "sparkles.svg" => vec!["tool-beauty-shell.svg", "tool-clean-paste.svg"],
            "image.svg" => vec!["tool-photo-viewer.svg"],
            "crosshair.svg" => vec!["tool-spotlight.svg"],
            "pipette.svg" => vec!["tool-color-picker.svg"],
            "scan-text.svg" => vec!["tool-ocr.svg"],
            "languages.svg" => vec!["tool-translate.svg"],
            "square-check.svg" => vec!["tool-todo.svg"],
            "clipboard-list.svg" => vec!["tool-clipboard.svg", "nav-input.svg"],
            "text-cursor.svg" => vec!["tool-phrase.svg"],
            "keyboard.svg" => vec!["tool-key-remap.svg"],
            "command.svg" => vec!["tool-keycast.svg", "tool-command-palette.svg"],
            "layers.svg" => vec!["tool-workspaces.svg"],
            "mouse-pointer.svg" => vec!["tool-mouse-gesture.svg"],
            "layout-grid.svg" => vec!["tool-snap-zones.svg", "nav-window.svg"],
            "app-window.svg" => vec!["tool-alt-tab.svg"],
            "folder-open.svg" => vec!["tool-file-dialog.svg"],
            "lock-open.svg" => vec!["tool-locksmith.svg"],
            "terminal.svg" => vec!["tool-port-killer.svg", "nav-devtools.svg"],
            "sun-moon.svg" => vec!["tool-awake-dimmer.svg"],
            "volume-2.svg" => vec!["tool-audio-switch.svg"],
            "palette.svg" => vec!["nav-settings.svg"],
            "settings.svg" => vec!["nav-settings.svg"],
            "sun.svg" => vec!["act-theme-sun.svg"],
            "moon.svg" => vec!["act-theme-moon.svg"],
            "check.svg" => vec!["act-check.svg"],
            "x.svg" => vec!["act-close.svg"],
            "chevron-right.svg" => vec!["act-chevron-right.svg"],
            _ => Vec::new(),
        }
    }

    fn try_load_from_disk(&self, path: &str) -> Option<Vec<u8>> {
        let candidates: Vec<PathBuf> = if path == BRAND_SVG_KEY {
            vec![PathBuf::from("brand").join("coop.svg")]
        } else if path == BRAND_BLUE_SVG_KEY {
            vec![
                PathBuf::from("brand").join("coop_blue.svg"),
                PathBuf::from("brand").join("coop.svg"),
            ]
        } else if path == BRAND_MARK_SVG_KEY {
            vec![PathBuf::from("brand").join("coop_mark.svg")]
        } else if let Some(icon_file) = path.strip_prefix("coop-icons/") {
            let mut list = vec![PathBuf::from("icons").join(icon_file)];
            for mapped in Self::disk_icon_candidates(icon_file) {
                list.push(PathBuf::from("icons").join(mapped));
            }
            list
        } else {
            return None;
        };
        if !self.cache.is_empty() {
            for rel in &candidates {
                let key = rel.to_string_lossy().replace('\\', "/");
                if let Some(bytes) = self.cache.get(&key) {
                    return Some(bytes.clone());
                }
            }
            return None;
        }
        for root in &self.asset_roots {
            for rel in &candidates {
                let full = root.join(rel);
                if let Ok(bytes) = std::fs::read(&full) {
                    if !bytes.is_empty() {
                        return Some(bytes);
                    }
                }
            }
        }
        None
    }

    fn load_illustration_svg(&self, path: &str) -> Option<Vec<u8>> {
        let tail = path.strip_prefix("illustrations/")?.strip_suffix(".svg")?;
        let (base_key, theme_tag) = match tail.split_once("__") {
            Some((k, t)) => (k, t),
            None => (tail, "clay_light"),
        };
        let raw_svg = self
            .cache
            .get(&format!("illustrations/{base_key}.svg"))
            .and_then(|b| std::str::from_utf8(b).ok().map(str::to_string))
            .or_else(|| {
                self.asset_roots.iter().find_map(|root| {
                    let p = root.join("illustrations").join(format!("{base_key}.svg"));
                    std::fs::read_to_string(p).ok().filter(|s| !s.is_empty())
                })
            })
            .or_else(|| {
                match base_key {
                    "file_search" => Some(ILLUS_FILE_SEARCH_SVG.to_string()),
                    "snip" => Some(ILLUS_SNIP_SVG.to_string()),
                    "ocr" => Some(ILLUS_OCR_SVG.to_string()),
                    "color_picker" => Some(ILLUS_COLOR_PICKER_SVG.to_string()),
                    _ => None,
                }
            })?;
        Some(remap_illustration_theme(raw_svg, theme_tag).into_bytes())
    }

    pub fn asset_roots(&self) -> &[PathBuf] {
        &self.asset_roots
    }
}

fn remap_illustration_theme(mut svg: String, theme_tag: &str) -> String {
    let pairs: &[(&str, &str)] = match theme_tag {
        "clay_dark" => &[
            ("#FEFEFE", "#2E2D2B"),
            ("#FAF8F5", "#383735"),
            ("#EFECE6", "#242321"),
            ("#DDD8CF", "#4A4845"),
            ("#2C2A27", "#ECEAE4"),
            ("#8E8980", "#9E9A92"),
            ("#C96442", "#DB8566"),
            ("#F6E7DF", "#4A332A"),
            ("#3F67C6", "#8EB0F5"),
            ("#E9EFFC", "#28344F"),
            ("#3B8559", "#7FD19E"),
            ("#E7F4EC", "#243D30"),
            ("#8A4FA8", "#C99BE6"),
            ("#F3E8FA", "#3D2B4A"),
            ("#B87A1E", "#E8BF76"),
            ("#FBF0DD", "#463822"),
        ],
        "blue_light" => &[
            ("#FEFEFE", "#FFFFFF"),
            ("#FAF8F5", "#F7F9FC"),
            ("#EFECE6", "#ECEFF4"),
            ("#DDD8CF", "#D7DCE3"),
            ("#2C2A27", "#1B1F24"),
            ("#8E8980", "#6E7681"),
            ("#C96442", "#0067C0"),
            ("#F6E7DF", "#E3EEF9"),
        ],
        "blue_dark" => &[
            ("#FEFEFE", "#353537"),
            ("#FAF8F5", "#3E3E41"),
            ("#EFECE6", "#28282A"),
            ("#DDD8CF", "#4F4F54"),
            ("#2C2A27", "#F2F4F8"),
            ("#8E8980", "#A0A2A8"),
            ("#C96442", "#60B8F0"),
            ("#F6E7DF", "#264057"),
            ("#3F67C6", "#7FB4F5"),
            ("#E9EFFC", "#253652"),
            ("#3B8559", "#79D19B"),
            ("#E7F4EC", "#233C2F"),
            ("#8A4FA8", "#C89BE8"),
            ("#F3E8FA", "#3B2B4A"),
            ("#B87A1E", "#E8C074"),
            ("#FBF0DD", "#453821"),
        ],
        _ => return svg,
    };
    // All palette entries are fixed-width ASCII. Reuse the source allocation.
    let mut cursor = 0;
    while let Some(offset) = svg[cursor..].find('#') {
        let start = cursor + offset;
        cursor = start + 1;
        if let Some((from, to)) = pairs.iter().find(|(from, _)| svg[start..].starts_with(from)) {
            svg.replace_range(start..start + from.len(), to);
            cursor = start + to.len();
        }
    }
    svg
}

#[cfg(test)]
fn illustration_path(tool_key: &str, tokens: &CoopThemeTokens) -> Option<SharedString> {
    if !matches!(tool_key, "file_search" | "snip" | "ocr" | "color_picker") {
        return None;
    }
    let tag = match (tokens.variant, tokens.dark) {
        (ThemeVariant::Clay, false) => "clay_light",
        (ThemeVariant::Clay, true) => "clay_dark",
        (ThemeVariant::Blue, false) => "blue_light",
        (ThemeVariant::Blue, true) => "blue_dark",
    };
    Some(SharedString::from(format!(
        "illustrations/{tool_key}__{tag}.svg"
    )))
}

/// Scope decoded pixels and atlas entries to consecutive frames of this themed
/// card. GPUI's element cache cancels unfinished loads and calls drop_image on
/// release, including when navigation removes the whole home page.
#[cfg(test)]
pub fn hero_illustration_key(tool_key: &str, tokens: &CoopThemeTokens) -> Option<ImageSource> {
    let path = illustration_path(tool_key, tokens)?;
    let resource = Resource::Embedded(path.clone());
    Some(ImageSource::from(move |window: &mut Window, cx: &mut App| {
        retain_all(path.clone())
            .provide(window, cx)
            .load(&resource, window, cx)
    }))
}

/// Decode the embedded 128x128 full-color brand PNG once via GPUI's native
/// `Image::to_image_data` pipeline (same BGRA upload path as `clipboard_media` and `grain_tile`).
pub fn brand_render_image() -> Option<Arc<RenderImage>> {
    static BRAND_IMAGE: OnceLock<Option<Arc<RenderImage>>> = OnceLock::new();
    BRAND_IMAGE
        .get_or_init(|| {
            let renderer = SvgRenderer::new(Arc::new(CoopAssets {
                asset_roots: Vec::new(),
                cache: HashMap::new(),
            }));
            Image::from_bytes(ImageFormat::Png, BRAND_PNG_BYTES.to_vec())
                .to_image_data(renderer)
                .ok()
        })
        .clone()
}

/// Render the unframed full-color Co-op Tools brand icon at the requested DIP size.
pub fn brand_logo(size_px: f32) -> AnyElement {
    if let Some(image) = brand_render_image() {
        img(image)
            .w(px(size_px))
            .h(px(size_px))
            .flex_shrink_0()
            .object_fit(ObjectFit::Contain)
            .into_any_element()
    } else {
        gpui_kit::svg()
            .path(BRAND_MARK_SVG_KEY)
            .size(px(size_px))
            .flex_shrink_0()
            .into_any_element()
    }
}

pub fn coop_icon_path(name: &str) -> SharedString {
    let canonical = match name {
        "check-square" | "check-circle" => "square-check",
        "alert-circle" => "circle-alert",
        "trash" => "trash-2",
        "sliders" => "sliders-horizontal",
        "refresh" => "refresh-cw",
        other => other,
    };
    SharedString::from(format!("coop-icons/{canonical}.svg"))
}

pub fn coop_icon(name: &str, size_px: f32) -> Svg {
    gpui_kit::svg()
        .path(coop_icon_path(name))
        .size(px(size_px))
        .flex_shrink_0()
}

const BUILTIN_SVGS: &[(&str, &str)] = &[
    ("coop-icons/home.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M3 10.5 12 3l9 7.5"/><path d="M5 9.5V20a1 1 0 0 0 1 1h12a1 1 0 0 0 1-1V9.5"/></svg>"##),
    ("coop-icons/search.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><circle cx="11" cy="11" r="7.5"/><path d="m20.5 20.5-4.2-4.2"/></svg>"##),
    ("coop-icons/scissors.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><circle cx="6" cy="6" r="3"/><circle cx="6" cy="18" r="3"/><path d="M8.5 8.5 20 20"/><path d="M20 4 8.5 15.5"/></svg>"##),
    ("coop-icons/camera.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M4 8a2 2 0 0 1 2-2h2l1.5-2h5L16 6h2a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2Z"/><circle cx="12" cy="13" r="3.2"/></svg>"##),
    ("coop-icons/pin.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M12 16v6"/><path d="M8 4h8l-1 5 3 3v2H6v-2l3-3Z"/></svg>"##),
    ("coop-icons/scroll.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="5" y="3" width="14" height="18" rx="2"/><path d="M9 8h6"/><path d="M9 12h6"/><path d="M9 16h4"/></svg>"##),
    ("coop-icons/sparkles.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M12 3l1.8 5.2L19 10l-5.2 1.8L12 17l-1.8-5.2L5 10l5.2-1.8Z"/><path d="M19 3v3"/><path d="M20.5 4.5h-3"/></svg>"##),
    ("coop-icons/scan-text.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M3 7V5a2 2 0 0 1 2-2h2"/><path d="M17 3h2a2 2 0 0 1 2 2v2"/><path d="M21 17v2a2 2 0 0 1-2 2h-2"/><path d="M7 21H5a2 2 0 0 1-2-2v-2"/><path d="M7 9h10"/><path d="M7 13h8"/><path d="M7 17h5"/></svg>"##),
    ("coop-icons/languages.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M4 5h8"/><path d="M8 3v2"/><path d="M5 12c2.5-1.5 4.5-4 5.5-7"/><path d="M6 8c1.5 2 3.5 3.5 5.5 4.5"/><path d="M13 20l3.5-9L20 20"/><path d="M14.2 17h4.6"/></svg>"##),
    ("coop-icons/clipboard-list.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="8" y="2.5" width="8" height="3.5" rx="1"/><path d="M16 4h2a2 2 0 0 1 2 2v14a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2V6a2 2 0 0 1 2-2h2"/><path d="M9 11h6"/><path d="M9 15h6"/></svg>"##),
    ("coop-icons/keyboard.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="2" y="5" width="20" height="14" rx="2"/><path d="M6 9h.01"/><path d="M10 9h.01"/><path d="M14 9h.01"/><path d="M18 9h.01"/><path d="M7 15h10"/></svg>"##),
    ("coop-icons/text-cursor.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M9 5h6"/><path d="M9 19h6"/><path d="M12 5v14"/></svg>"##),
    ("coop-icons/square-check.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="3" y="3" width="18" height="18" rx="2.5"/><path d="m8.5 12 2.5 2.5 4.8-5"/></svg>"##),
    ("coop-icons/mouse-pointer.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="m4 4 7 16 2.6-6.4L20 11Z"/></svg>"##),
    ("coop-icons/layout-grid.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="3" y="3" width="7.5" height="7.5" rx="1.5"/><rect x="13.5" y="3" width="7.5" height="7.5" rx="1.5"/><rect x="3" y="13.5" width="7.5" height="7.5" rx="1.5"/><rect x="13.5" y="13.5" width="7.5" height="7.5" rx="1.5"/></svg>"##),
    ("coop-icons/app-window.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="2.5" y="4" width="19" height="16" rx="2"/><path d="M2.5 8.5h19"/><path d="M7 6.2h.01"/><path d="M10.5 6.2h.01"/></svg>"##),
    ("coop-icons/folder-open.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M3 6a2 2 0 0 1 2-2h4l2 2h8a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2Z"/></svg>"##),
    ("coop-icons/lock-open.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="4" y="11" width="16" height="10" rx="2"/><path d="M8 11V7a4 4 0 0 1 7.6-1.7"/></svg>"##),
    ("coop-icons/image.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="3" y="3" width="18" height="18" rx="2"/><circle cx="8.5" cy="8.5" r="1.5"/><path d="m21 15-4.5-4.5L6 21"/></svg>"##),
    ("coop-icons/eye.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M2 12s3.8-6.5 10-6.5S22 12 22 12s-3.8 6.5-10 6.5S2 12 2 12Z"/><circle cx="12" cy="12" r="2.8"/></svg>"##),
    ("coop-icons/pipette.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="m14 5 5 5"/><path d="M18.5 3.5a2.1 2.1 0 0 1 3 3L11 17l-5 2 2-5Z"/></svg>"##),
    ("coop-icons/terminal.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="m5 17 5-5-5-5"/><path d="M12 18h7"/></svg>"##),
    ("coop-icons/sun-moon.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><circle cx="12" cy="12" r="4"/><path d="M12 2.5v2"/><path d="M12 19.5v2"/><path d="m4.9 4.9 1.4 1.4"/><path d="m17.7 17.7 1.4 1.4"/><path d="M2.5 12h2"/><path d="M19.5 12h2"/></svg>"##),
    ("coop-icons/volume-2.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M11 5 6 9H3v6h3l5 4Z"/><path d="M15.5 8.5a5 5 0 0 1 0 7"/><path d="M18.5 5.5a9 9 0 0 1 0 13"/></svg>"##),
    ("coop-icons/palette.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M12 3a9 9 0 1 0 0 18h1.5a2 2 0 0 0 1.4-3.4l-.4-.4a2 2 0 0 1 1.4-3.4H18a3 3 0 0 0 3-3A8 8 0 0 0 12 3Z"/><circle cx="7.5" cy="10.5" r=".8"/><circle cx="10.5" cy="7.5" r=".8"/><circle cx="15" cy="8.5" r=".8"/></svg>"##),
    ("coop-icons/command.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M15 6v12a3 3 0 1 0 3-3H6a3 3 0 1 0 3 3V6a3 3 0 1 0-3 3h12a3 3 0 1 0-3-3"/></svg>"##),
    ("coop-icons/cpu.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="5" y="5" width="14" height="14" rx="2"/><rect x="9" y="9" width="6" height="6"/><path d="M9 2v3"/><path d="M15 2v3"/><path d="M9 19v3"/><path d="M15 19v3"/><path d="M2 9h3"/><path d="M2 15h3"/><path d="M19 9h3"/><path d="M19 15h3"/></svg>"##),
    ("coop-icons/settings.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><circle cx="12" cy="12" r="3"/><path d="M19.4 15a1.7 1.7 0 0 0 .3 1.8l.1.1a2 2 0 1 1-2.8 2.8l-.1-.1a1.7 1.7 0 0 0-1.8-.3 1.7 1.7 0 0 0-1 1.5V21a2 2 0 1 1-4 0v-.1a1.7 1.7 0 0 0-1-1.5 1.7 1.7 0 0 0-1.8.3l-.1.1a2 2 0 1 1-2.8-2.8l.1-.1a1.7 1.7 0 0 0 .3-1.8 1.7 1.7 0 0 0-1.5-1H3a2 2 0 1 1 0-4h.1a1.7 1.7 0 0 0 1.5-1 1.7 1.7 0 0 0-.3-1.8l-.1-.1a2 2 0 1 1 2.8-2.8l.1.1a1.7 1.7 0 0 0 1.8.3h.1a1.7 1.7 0 0 0 1-1.5V3a2 2 0 1 1 4 0v.1a1.7 1.7 0 0 0 1 1.5 1.7 1.7 0 0 0 1.8-.3l.1-.1a2 2 0 1 1 2.8 2.8l-.1.1a1.7 1.7 0 0 0-.3 1.8v.1a1.7 1.7 0 0 0 1.5 1H21a2 2 0 1 1 0 4h-.1a1.7 1.7 0 0 0-1.5 1Z"/></svg>"##),
    ("coop-icons/chevron-right.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="m9 18 6-6-6-6"/></svg>"##),
    ("coop-icons/x.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M18 6 6 18"/><path d="m6 6 12 12"/></svg>"##),
    ("coop-icons/check.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M20 6 9 17l-5-5"/></svg>"##),
    ("coop-icons/moon.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M20.5 14.5A8.5 8.5 0 1 1 9.5 3.5a6.8 6.8 0 0 0 11 11Z"/></svg>"##),
    ("coop-icons/sun.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><circle cx="12" cy="12" r="4"/><path d="M12 2v2"/><path d="M12 20v2"/><path d="m4.9 4.9 1.4 1.4"/><path d="m17.7 17.7 1.4 1.4"/><path d="M2 12h2"/><path d="M20 12h2"/><path d="m6.3 17.7-1.4 1.4"/><path d="m19.1 4.9-1.4 1.4"/></svg>"##),
    ("coop-icons/monitor.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><rect x="2" y="3" width="20" height="14" rx="2"/><path d="M8 21h8"/><path d="M12 17v4"/></svg>"##),
    ("coop-icons/layers.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="m12 3 9 4.5-9 4.5-9-4.5Z"/><path d="m3 12 9 4.5 9-4.5"/><path d="m3 16.5 9 4.5 9-4.5"/></svg>"##),
    ("coop-icons/crosshair.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><circle cx="12" cy="12" r="8"/><path d="M12 2v4"/><path d="M12 18v4"/><path d="M2 12h4"/><path d="M18 12h4"/></svg>"##),
    ("coop-icons/sliders-horizontal.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M4 6h7"/><path d="M15 6h5"/><path d="M11 4v4"/><path d="M4 12h11"/><path d="M19 12h1"/><path d="M15 10v4"/><path d="M4 18h3"/><path d="M11 18h9"/><path d="M7 16v4"/></svg>"##),
    ("coop-icons/gauge.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="m12 14 4-4"/><path d="M3.5 19a10 10 0 1 1 17 0"/></svg>"##),
    ("coop-icons/shield.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M12 3 5 6v6c0 5 3.5 8 7 9 3.5-1 7-4 7-9V6Z"/></svg>"##),
    ("coop-icons/refresh-cw.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M3 12a9 9 0 0 1 15.4-6.3L21 8"/><path d="M21 3v5h-5"/><path d="M21 12a9 9 0 0 1-15.4 6.3L3 16"/><path d="M8 16H3v5"/></svg>"##),
    ("coop-icons/trash-2.svg", r##"<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M3 6h18"/><path d="M19 6v14a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2V6"/><path d="M8 6V4a2 2 0 0 1 2-2h4a2 2 0 0 1 2 2v2"/><path d="M10 11v6"/><path d="M14 11v6"/></svg>"##),
];

impl AssetSource for CoopAssets {
    fn load(&self, path: &str) -> Result<Option<Cow<'static, [u8]>>> {
        if path.starts_with("illustrations/") {
            if let Some(bytes) = self.load_illustration_svg(path) {
                return Ok(Some(Cow::Owned(bytes)));
            }
        }
        if let Some(bytes) = self.try_load_from_disk(path) {
            return Ok(Some(Cow::Owned(bytes)));
        }
        if path == BRAND_SVG_KEY || path == BRAND_BLUE_SVG_KEY || path == BRAND_MARK_SVG_KEY {
            return Ok(Some(Cow::Borrowed(FALLBACK_BRAND_MARK_SVG.as_bytes())));
        }
        if let Some((_, svg)) = BUILTIN_SVGS.iter().find(|(k, _)| *k == path) {
            return Ok(Some(Cow::Borrowed(svg.as_bytes())));
        }
        gpui_kit::assets::Assets.load(path)
    }

    fn list(&self, path: &str) -> Result<Vec<SharedString>> {
        let mut out = gpui_kit::assets::Assets.list(path)?;
        if BRAND_SVG_KEY.starts_with(path) {
            out.push(SharedString::from(BRAND_SVG_KEY));
        }
        if BRAND_MARK_SVG_KEY.starts_with(path) {
            out.push(SharedString::from(BRAND_MARK_SVG_KEY));
        }
        for (k, _) in BUILTIN_SVGS {
            if k.starts_with(path) {
                out.push(SharedString::from(*k));
            }
        }
        Ok(out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::theme::ColorSchemeMode;

    #[test]
    fn themed_cards_use_scoped_sources_and_full_resolution_pixels() {
        let assets = Arc::new(CoopAssets { asset_roots: Vec::new(), cache: HashMap::new() });
        let renderer = SvgRenderer::new(assets.clone());
        let mut paths = std::collections::HashSet::new();
        for variant in [ThemeVariant::Clay, ThemeVariant::Blue] {
            for mode in [ColorSchemeMode::Light, ColorSchemeMode::Dark] {
                let tokens = CoopThemeTokens::resolve(variant, mode, false);
                for &key in crate::catalog::FEATURED_HOME_TOOL_KEYS {
                    assert!(matches!(
                        hero_illustration_key(key, &tokens),
                        Some(ImageSource::Custom(_))
                    ));
                    let path = illustration_path(key, &tokens).unwrap();
                    let svg = assets.load(&path).unwrap().unwrap();
                    let frame = renderer.render_single_frame(&svg, 1.0).unwrap();
                    assert_eq!(frame.as_bytes(0).unwrap().len(), 720 * 296 * 4);
                    assert!(paths.insert(path));
                }
            }
        }
        assert_eq!(paths.len(), 4 * crate::catalog::FEATURED_HOME_TOOL_KEYS.len());
    }

    #[test]
    fn builtin_trash_2_icon_loads_offline_without_text_tags() {
        assert_eq!(coop_icon_path("trash-2").as_ref(), "coop-icons/trash-2.svg");
        assert_eq!(coop_icon_path("trash").as_ref(), "coop-icons/trash-2.svg");
        let assets = Arc::new(CoopAssets { asset_roots: Vec::new(), cache: HashMap::new() });
        let bytes = assets.load("coop-icons/trash-2.svg").unwrap().unwrap();
        let svg = std::str::from_utf8(&bytes).unwrap();
        assert!(svg.contains("viewBox=\"0 0 24 24\""));
        assert!(svg.contains("stroke=\"currentColor\""));
        assert!(!svg.to_ascii_lowercase().contains("<text"));
        let listed = assets.list("coop-icons/").unwrap();
        assert!(listed.iter().any(|p| p.as_ref() == "coop-icons/trash-2.svg"));
        let renderer = SvgRenderer::new(assets);
        let frame = renderer.render_single_frame(&bytes, 1.0).unwrap();
        assert!(!frame.as_bytes(0).unwrap().is_empty());
    }
}
