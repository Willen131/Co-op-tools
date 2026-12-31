// Purpose: 16-locale i18n dictionary loader backed by resources/i18n/locales/*.json.
// Entry: I18nCatalog, LOCALE_SPECS, LocaleSpec, resolve_locale_spec().
// Scope: L5 ui_host/gpui_shell runtime localization with English fallback and Arabic RTL flag.
// Ownership: Per-section dictionaries shared via Arc across shell and subviews.
// Thread: Send+Sync. Cold sections initialize once across cloned catalogs.
// Failure: Missing locale file or key cleanly falls back to en -> caller default.

use std::collections::{HashMap, VecDeque};
use std::fs::File;
use std::hash::{DefaultHasher, Hash, Hasher};
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, OnceLock};
use std::time::{Duration, SystemTime};

use serde_json::{value::RawValue, Value};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct LocaleSpec {
    pub code: &'static str,
    pub native_name: &'static str,
    pub english_name: &'static str,
    pub rtl: bool,
}

pub const LOCALE_SPECS: &[LocaleSpec] = &[
    LocaleSpec {
        code: "zh",
        native_name: "简体中文",
        english_name: "Chinese (Simplified)",
        rtl: false,
    },
    LocaleSpec {
        code: "zh-TW",
        native_name: "繁體中文",
        english_name: "Chinese (Traditional)",
        rtl: false,
    },
    LocaleSpec {
        code: "en",
        native_name: "English",
        english_name: "English",
        rtl: false,
    },
    LocaleSpec {
        code: "ja",
        native_name: "日本語",
        english_name: "Japanese",
        rtl: false,
    },
    LocaleSpec {
        code: "ko",
        native_name: "한국어",
        english_name: "Korean",
        rtl: false,
    },
    LocaleSpec {
        code: "de",
        native_name: "Deutsch",
        english_name: "German",
        rtl: false,
    },
    LocaleSpec {
        code: "fr",
        native_name: "Français",
        english_name: "French",
        rtl: false,
    },
    LocaleSpec {
        code: "es",
        native_name: "Español",
        english_name: "Spanish",
        rtl: false,
    },
    LocaleSpec {
        code: "it",
        native_name: "Italiano",
        english_name: "Italian",
        rtl: false,
    },
    LocaleSpec {
        code: "pt-BR",
        native_name: "Português (Brasil)",
        english_name: "Portuguese (Brazil)",
        rtl: false,
    },
    LocaleSpec {
        code: "ru",
        native_name: "Русский",
        english_name: "Russian",
        rtl: false,
    },
    LocaleSpec {
        code: "pl",
        native_name: "Polski",
        english_name: "Polish",
        rtl: false,
    },
    LocaleSpec {
        code: "tr",
        native_name: "Türkçe",
        english_name: "Turkish",
        rtl: false,
    },
    LocaleSpec {
        code: "vi",
        native_name: "Tiếng Việt",
        english_name: "Vietnamese",
        rtl: false,
    },
    LocaleSpec {
        code: "id",
        native_name: "Bahasa Indonesia",
        english_name: "Indonesian",
        rtl: false,
    },
    LocaleSpec {
        code: "ar",
        native_name: "العربية",
        english_name: "Arabic",
        rtl: true,
    },
];

pub fn resolve_locale_spec(code: &str) -> LocaleSpec {
    let normalized = code.trim().replace('_', "-");
    let trimmed = normalized.as_str();
    if let Some(exact) = LOCALE_SPECS
        .iter()
        .find(|s| s.code.eq_ignore_ascii_case(trimmed))
    {
        return *exact;
    }
    let lower = trimmed.to_ascii_lowercase();
    if lower.starts_with("zh-tw") || lower.starts_with("zh-hk") || lower.starts_with("zh-hant") {
        return LOCALE_SPECS[1];
    }
    if lower.starts_with("zh-") {
        return LOCALE_SPECS[0];
    }
    if lower == "pt" || lower.starts_with("pt-") {
        return LOCALE_SPECS[9];
    }
    if let Some(prefix) = lower.split(['-', '_']).next() {
        if let Some(found) = LOCALE_SPECS
            .iter()
            .find(|s| s.code.eq_ignore_ascii_case(prefix))
        {
            return *found;
        }
    }
    LOCALE_SPECS[2]
}

#[derive(Debug, Clone)]
pub struct I18nCatalog {
    active: LocaleSpec,
    locales_dir: Option<PathBuf>,
    primary: Arc<Dictionary>,
    fallback_en: Arc<OnceLock<Arc<Dictionary>>>,
    cache: Arc<DictionaryCache>,
    available_count: usize,
}

impl Default for I18nCatalog {
    fn default() -> Self {
        Self::load("zh")
    }
}

fn find_locales_dir() -> Option<PathBuf> {
    if let Ok(env_dir) = std::env::var("COOP_LOCALES_DIR") {
        let p = PathBuf::from(env_dir);
        if p.is_dir() {
            return Some(std::path::absolute(&p).unwrap_or(p));
        }
    }
    let mut roots = Vec::new();
    if let Ok(exe) = std::env::current_exe() {
        if let Some(dir) = exe.parent() {
            for anc in dir.ancestors().take(7) {
                roots.push(anc.join("resources").join("i18n").join("locales"));
            }
        }
    }
    if let Ok(cwd) = std::env::current_dir() {
        for anc in cwd.ancestors().take(6) {
            roots.push(anc.join("resources").join("i18n").join("locales"));
        }
    }
    roots.into_iter().find(|p| p.is_dir())
}

#[cfg(test)]
fn read_locale_json(dir: Option<&Path>, code: &str) -> Value {
    let Some(dir) = dir else {
        return Value::Null;
    };
    let path = dir.join(format!("{code}.json"));
    let Ok(bytes) = std::fs::read(&path) else {
        return Value::Null;
    };
    serde_json::from_slice(&bytes).unwrap_or(Value::Null)
}

fn lookup_path<'a>(root: &'a Value, dotted: &str) -> Option<&'a str> {
    let mut cur = root;
    for seg in dotted.split('.') {
        cur = cur.get(seg)?;
    }
    cur.as_str().filter(|s| !s.trim().is_empty())
}

// Index borrowed JSON sections once. Do not keep the source buffer or build a
// second full tree when a drawer asks for its first translation.
#[derive(Debug)]
struct Section {
    offset: u64,
    length: usize,
    fingerprint: u64,
    value: OnceLock<Option<Value>>,
}

fn fingerprint(bytes: &[u8]) -> u64 {
    let mut hasher = DefaultHasher::new();
    bytes.hash(&mut hasher);
    hasher.finish()
}

impl Section {
    fn read(&self, path: &Path) -> Option<Value> {
        let mut file = File::open(path).ok()?;
        file.seek(SeekFrom::Start(self.offset)).ok()?;
        let mut bytes = vec![0; self.length];
        file.read_exact(&mut bytes).ok()?;
        // A pack replaced since indexing must never resolve an unrelated group
        // at the same offset. The next catalog load will pick up the new pack.
        if fingerprint(&bytes) != self.fingerprint {
            return None;
        }
        serde_json::from_slice(&bytes).ok()
    }
}

// Windows can preserve both creation and write times on a replacement. Include
// the filesystem change time, which also changes on restoring a write time.
#[cfg(windows)]
fn change_time(file: &File) -> Option<SystemTime> {
    use std::os::windows::io::{AsRawHandle, RawHandle};
    #[repr(C)]
    #[derive(Default)]
    struct BasicInfo {
        created: i64,
        accessed: i64,
        written: i64,
        changed: i64,
        attributes: u32,
    }
    #[link(name = "kernel32")]
    extern "system" {
        fn GetFileInformationByHandleEx(
            file: RawHandle,
            class: i32,
            info: *mut std::ffi::c_void,
            size: u32,
        ) -> i32;
    }
    let mut info = BasicInfo::default();
    // SAFETY: file stays open for this call. FileBasicInfo (0) writes one
    // FILE_BASIC_INFO to the supplied aligned, size-checked buffer.
    let ok = unsafe {
        GetFileInformationByHandleEx(
            file.as_raw_handle(),
            0,
            std::ptr::from_mut(&mut info).cast(),
            std::mem::size_of::<BasicInfo>() as u32,
        )
    };
    // FILETIME counts 100 ns ticks since 1601.
    const UNIX_EPOCH_TICKS: i64 = 116_444_736_000_000_000;
    if ok == 0 || info.changed < UNIX_EPOCH_TICKS {
        return None;
    }
    let ticks = (info.changed - UNIX_EPOCH_TICKS) as u64;
    SystemTime::UNIX_EPOCH.checked_add(Duration::from_nanos(ticks.checked_mul(100)?))
}

#[derive(Debug, PartialEq, Eq)]
struct FileStamp {
    len: u64,
    modified: SystemTime,
    changed: SystemTime,
}

impl FileStamp {
    fn read(file: &File) -> Option<Self> {
        let metadata = file.metadata().ok()?;
        let modified = metadata.modified().ok()?;
        #[cfg(windows)]
        let changed = change_time(file)?;
        #[cfg(unix)]
        let changed = {
            use std::os::unix::fs::MetadataExt;
            SystemTime::UNIX_EPOCH.checked_add(Duration::new(
                metadata.ctime().try_into().ok()?,
                metadata.ctime_nsec().try_into().ok()?,
            ))?
        };
        #[cfg(not(any(windows, unix)))]
        let changed = modified;
        Some(Self {
            len: metadata.len(),
            modified,
            changed,
        })
    }

    // Several saves can share one filesystem timestamp. Never admit a
    // snapshot from that time window, even if the writer restores mtime.
    fn settled(&self) -> bool {
        self.changed.max(self.modified).elapsed()
            .is_ok_and(|age| age >= Duration::from_secs(2))
    }
}

// Only catalogs in the same shell share this pair. Evict before allocating
// the replacement's input buffer. Active catalogs keep their own snapshots.
#[derive(Debug, Default)]
struct DictionaryCache(Mutex<VecDeque<(FileStamp, Arc<Dictionary>)>>);

impl DictionaryCache {
    fn load(&self, dir: Option<&Path>, code: &str) -> Arc<Dictionary> {
        let mut entries = self.0.lock().unwrap_or_else(|e| e.into_inner());
        entries.retain(|(_, d)| d.path.parent() == dir && d.reusable());
        let Some(dir) = dir else {
            return Arc::default();
        };
        let path = dir.join(format!("{code}.json"));
        let prior = entries
            .iter()
            .position(|(_, d)| d.path == path)
            .and_then(|i| entries.remove(i));
        let Ok(mut file) = File::open(&path) else {
            return Arc::default();
        };
        let stamp = FileStamp::read(&file);
        if let Some((old, dict)) = prior {
            if Some(&old) == stamp.as_ref() {
                entries.push_back((old, dict.clone()));
                return dict;
            }
        }
        if entries.len() == 2 {
            entries.pop_front();
        }
        let mut bytes = Vec::new();
        if let Some(s) = &stamp {
            if bytes.try_reserve_exact(s.len as usize).is_err() {
                return Arc::default();
            }
        }
        if file.read_to_end(&mut bytes).is_err() {
            return Arc::default();
        }
        let stable = stamp.filter(|s| s.settled() && Some(s) == FileStamp::read(&file).as_ref());
        drop(file);
        let dict = Arc::new(Dictionary::parse(path, &bytes));
        if let Some(stamp) = stable.filter(|_| dict.reusable()) {
            entries.push_back((stamp, dict.clone()));
        }
        dict
    }
}

#[derive(Debug, Default)]
struct Dictionary {
    path: PathBuf,
    sections: HashMap<String, Section>,
}

impl Dictionary {
    fn parse(path: PathBuf, bytes: &[u8]) -> Self {
        let groups: HashMap<String, &RawValue> =
            serde_json::from_slice(bytes).unwrap_or_default();
        let mut sections = HashMap::with_capacity(groups.len());
        for (name, raw) in groups {
            // Borrowed RawValue points directly into the input, including quotes.
            let slice = raw.get().as_bytes();
            let section = Section {
                offset: (slice.as_ptr() as usize - bytes.as_ptr() as usize) as u64,
                length: slice.len(),
                fingerprint: fingerprint(slice),
                value: OnceLock::new(),
            };
            // Prime groups used by the home page while their bytes are available.
            if matches!(
                name.as_str(),
                "app" | "common" | "nav" | "coop" | "general" | "search"
            ) {
                section.value.get_or_init(|| serde_json::from_slice(slice).ok());
            }
            sections.insert(name, section);
        }
        Self { path, sections }
    }

    // Retry failed lazy reads on reload. Don't retain a heavily expanded
    // drawer dictionary when switching away from it.
    fn reusable(&self) -> bool {
        let mut loaded = 0;
        for section in self.sections.values() {
            match section.value.get() {
                Some(None) => return false,
                Some(Some(_)) => loaded += section.length,
                None => {}
            }
        }
        // Bound by indexed source sizes, not a prediction of serde's heap use.
        !self.sections.is_empty() && loaded <= 192 * 1024
    }

    fn get(&self, key: &str) -> Option<&str> {
        let (group, rest) = key.split_once('.')?;
        let section = self.sections.get(group)?;
        let value = section
            .value
            .get_or_init(|| section.read(&self.path))
            .as_ref()?;
        lookup_path(value, rest)
    }
}

impl I18nCatalog {
    pub fn load(code: &str) -> Self {
        Self::from_directory(code, find_locales_dir())
    }

    fn from_directory(code: &str, locales_dir: Option<PathBuf>) -> Self {
        Self::with_cache(code, locales_dir, Arc::default())
    }

    pub(crate) fn switch(&self, code: &str) -> Self {
        if self.locales_dir.is_some() {
            Self::with_cached_dir(
                code,
                self.locales_dir.clone(),
                self.available_count,
                self.cache.clone(),
            )
        } else {
            Self::with_cache(code, find_locales_dir(), self.cache.clone())
        }
    }

    fn with_cache(code: &str, locales_dir: Option<PathBuf>, cache: Arc<DictionaryCache>) -> Self {
        let available_count = locales_dir
            .as_deref()
            .map(|dir| {
                LOCALE_SPECS
                    .iter()
                    .filter(|spec| dir.join(format!("{}.json", spec.code)).is_file())
                    .count()
            })
            .unwrap_or(0);
        Self::with_cached_dir(code, locales_dir, available_count, cache)
    }

    fn with_cached_dir(
        code: &str,
        locales_dir: Option<PathBuf>,
        available_count: usize,
        cache: Arc<DictionaryCache>,
    ) -> Self {
        let active = resolve_locale_spec(code);
        let primary = cache.load(locales_dir.as_deref(), active.code);
        Self {
            active,
            locales_dir,
            primary,
            cache,
            fallback_en: Arc::default(),
            available_count,
        }
    }

    pub fn locale(&self) -> LocaleSpec {
        self.active
    }

    pub fn code(&self) -> &'static str {
        self.active.code
    }

    pub fn is_rtl(&self) -> bool {
        self.active.rtl
    }

    #[cfg(test)]
    pub fn available_locale_count(&self) -> usize {
        self.available_count
    }

    pub fn locales_dir(&self) -> Option<&Path> {
        self.locales_dir.as_deref()
    }

    pub fn get(&self, key: &str) -> Option<&str> {
        self.primary.get(key).or_else(|| {
            if self.active.code == "en" {
                return None;
            }
            self.fallback_en
                .get_or_init(|| self.cache.load(self.locales_dir(), "en"))
                .get(key)
        })
    }

    pub fn text(&self, key: &str) -> String {
        self.tr(key, key)
    }

    pub fn tr(&self, key: &str, default_text: &str) -> String {
        self.get(key)
            .map(ToOwned::to_owned)
            .unwrap_or_else(|| default_text.to_string())
    }

    pub fn tr_fmt(&self, key: &str, default_text: &str, vars: &[(&str, &str)]) -> String {
        let mut text = self.tr(key, default_text);
        for (k, v) in vars {
            text = text.replace(&format!("{{{{{k}}}}}"), v);
        }
        text
    }

    pub fn greeting_for_hour(&self, hour: u32) -> String {
        self.text(match hour {
            5..=11 => "coop.shell.morning",
            12..=17 => "coop.shell.afternoon",
            _ => "coop.shell.evening",
        })
    }

    /// Verify all 16 locale JSON files parse cleanly and contain required core keys.
    #[cfg(test)]
    pub fn verify_all_16_locales(
        &self,
        required_keys: &[&str],
    ) -> HashMap<&'static str, Vec<String>> {
        let mut missing = HashMap::new();
        for spec in LOCALE_SPECS {
            let tree = read_locale_json(self.locales_dir.as_deref(), spec.code);
            let mut absent = Vec::new();
            if tree.is_null() {
                absent.push("<file-missing-or-invalid-json>".to_string());
            } else {
                for key in required_keys {
                    if lookup_path(&tree, key).is_none() {
                        absent.push((*key).to_string());
                    }
                }
            }
            missing.insert(spec.code, absent);
        }
        missing
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn locale_count_preserves_host_filename_rules_and_construction_snapshot() {
        let dir = crate::test_temp_dir().join(format!("locale-count-{}", std::process::id()));
        std::fs::create_dir(&dir).unwrap();
        for file in ["en.json", "ZH.json", "fr.txt", "unlisted.json"] {
            std::fs::write(dir.join(file), b"{}").unwrap();
        }
        std::fs::create_dir(dir.join("ja.json")).unwrap();
        let count = || LOCALE_SPECS.iter().filter(|s| dir.join(format!("{}.json", s.code)).is_file()).count();
        let first_count = count();
        let first = I18nCatalog::from_directory("en", Some(dir.clone()));
        std::fs::write(dir.join("fr.json"), b"{}").unwrap();
        assert_eq!(first.available_locale_count(), first_count);
        assert_eq!(first.switch("fr").available_locale_count(), first_count);
        assert_eq!(I18nCatalog::from_directory("fr", Some(dir.clone())).available_locale_count(), count());
        for file in ["en.json", "ZH.json", "fr.txt", "unlisted.json", "fr.json"] {
            std::fs::remove_file(dir.join(file)).unwrap();
        }
        std::fs::remove_dir(dir.join("ja.json")).unwrap();
        std::fs::remove_dir(dir).unwrap();
    }

    #[test]
    fn language_switch_reuses_two_dictionaries_and_evicts_before_loading_a_third() {
        let dir = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../../resources/i18n/locales");
        let cache = Arc::new(DictionaryCache::default());
        let load = |code| I18nCatalog::with_cache(code, Some(dir.clone()), cache.clone());
        let en = load("en");
        let zh = load("zh");
        assert!(zh.get("clipboard.actionPaste").is_some());
        assert!(zh.fallback_en.get().is_none());
        assert!(zh.get("missing.key").is_none());
        assert!(Arc::ptr_eq(zh.fallback_en.get().unwrap(), &en.primary));
        let again = load("zh-CN");
        assert!(Arc::ptr_eq(&again.primary, &zh.primary));
        assert!(again.primary.sections["clipboard"].value.get().is_some());
        assert!(again.primary.sections["gpui"].value.get().is_none());
        let evicted = Arc::downgrade(&en.primary);
        drop((en, zh));
        assert!(load("ar").is_rtl());
        assert!(evicted.upgrade().is_none());
        assert!(Arc::ptr_eq(&load("zh").primary, &again.primary));
        assert_eq!(cache.0.lock().unwrap().len(), 2);
    }

    #[test]
    fn switching_revalidates_overrides_fallback_and_root() {
        let root = crate::test_temp_dir().join(format!("locale-switch-{}", std::process::id()));
        let other = root.join("other");
        std::fs::create_dir_all(&other).unwrap();
        std::fs::write(root.join("portable.flag"), b"").unwrap();
        let ar = root.join("ar.json");
        let en = root.join("en.json");
        std::fs::write(&ar, br#"{"nav":{"item":"one"}}"#).unwrap();
        std::fs::write(&en, br#"{"nav":{"other":"old"}}"#).unwrap();
        let cache = Arc::new(DictionaryCache::default());
        let load = |dir: &Path| I18nCatalog::with_cache("ar", Some(dir.to_owned()), cache.clone());
        let first = load(&root);
        assert_eq!(first.get("nav.other"), Some("old"));
        let modified = ar.metadata().unwrap().modified().unwrap();
        std::fs::write(&ar, br#"{"nav":{"item":"two"}}"#).unwrap();
        File::options()
            .write(true)
            .open(&ar)
            .unwrap()
            .set_modified(modified)
            .unwrap();
        std::fs::write(&en, br#"{"nav":{"other":"new"}}"#).unwrap();
        let updated = load(&root);
        assert_eq!(updated.get("nav.item"), Some("two"));
        assert_eq!(updated.get("nav.other"), Some("new"));
        assert_eq!(first.get("nav.item"), Some("one"));
        assert_eq!(first.get("nav.other"), Some("old"));
        std::fs::remove_file(&ar).unwrap();
        let missing = load(&root);
        assert_eq!(missing.available_locale_count(), 1);
        assert_eq!(missing.get("nav.item"), None);
        std::fs::write(other.join("ar.json"), br#"{"nav":{"item":"alt"}}"#).unwrap();
        assert_eq!(load(&other).get("nav.item"), Some("alt"));
        assert_eq!(load(&other).get("nav.other"), None);
        for file in [other.join("ar.json"), en, root.join("portable.flag")] {
            std::fs::remove_file(file).unwrap();
        }
        std::fs::remove_dir(other).unwrap();
        std::fs::remove_dir(root).unwrap();
    }

    #[test]
    fn drawer_lookup_loads_only_its_own_section() {
        let dir = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../../resources/i18n/locales");
        let catalog = I18nCatalog::from_directory("zh", Some(dir));
        let sections = &catalog.primary.sections;
        assert!(sections["clipboard"].value.get().is_none());
        assert!(catalog.clone().get("clipboard.actionPaste").is_some());
        assert!(sections["clipboard"].value.get().is_some());
        assert!(sections["gpui"].value.get().is_none());
        assert!(sections["textExpander"].value.get().is_none());
        assert!(catalog.fallback_en.get().is_none());
    }

    #[test]
    fn shell_dictionary_defers_legacy_pages_and_english_fallback() {
        let path = crate::test_temp_dir().join(format!("langfix-{}", std::process::id()));
        std::fs::create_dir_all(&path).unwrap();
        std::fs::write(path.join("portable.flag"), b"").unwrap();
        std::fs::write(
            path.join("ar.json"),
            br#"{"nav":{"settings":"local","empty":"   ","invalid":2},"legacy":{"item":"cold"}}"#,
        )
        .unwrap();
        std::fs::write(
            path.join("en.json"),
            br#"{"nav":{"empty":"fallback","invalid":"translated"}}"#,
        )
        .unwrap();
        let catalog = I18nCatalog::from_directory("ar", Some(path.clone()));
        assert_eq!(catalog.text("nav.settings"), "local");
        assert!(catalog.primary.sections["legacy"].value.get().is_none());
        assert!(catalog.fallback_en.get().is_none());
        assert_eq!(catalog.text("nav.empty"), "fallback");
        assert_eq!(catalog.text("nav.invalid"), "translated");
        assert_eq!(catalog.text("nav.unknown"), "nav.unknown");
        assert!(catalog.primary.sections["legacy"].value.get().is_none());
        assert_eq!(catalog.clone().text("legacy.item"), "cold");
        assert!(catalog.primary.sections["legacy"].value.get().is_some());
        let stale = I18nCatalog::from_directory("ar", Some(path.clone()));
        let file = path.join("ar.json");
        let changed = std::fs::read_to_string(&file).unwrap().replace("cold", "edit");
        std::fs::write(file, changed).unwrap();
        assert_eq!(stale.get("legacy.item"), None);
        assert_eq!(catalog.get("legacy.item"), Some("cold"));
        let fresh = I18nCatalog::from_directory("ar", Some(path.clone()));
        assert_eq!(fresh.get("legacy.item"), Some("edit"));
        for file in ["portable.flag", "ar.json", "en.json"] {
            std::fs::remove_file(path.join(file)).unwrap();
        }
        std::fs::remove_dir(path).unwrap();
    }
}
