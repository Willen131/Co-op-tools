// Purpose: Validate host registration reports against committed shortcuts.
// Entry: SettingsStore::apply_hotkeys, SettingsSnapshot::external_conflicts.
// Scope: Effective bindings, real registration failures and stale reports.
// Ownership: Transient fields on SettingsSnapshot, never serialized to settings.
// Thread: Shell UI handles a complete snapshot per host event.
// Failure: Missing or invalid registrations do not establish ownership.

use super::*;
use std::io::Read;

pub(super) fn read_bounded(path: &Path, limit: u64) -> io::Result<Vec<u8>> {
    let mut options = std::fs::File::options();
    options.read(true);
    #[cfg(windows)]
    {
        use std::os::windows::fs::OpenOptionsExt;
        use windows::Win32::Storage::FileSystem::FILE_FLAG_OPEN_REPARSE_POINT;
        options.custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0);
    }
    let file = options.open(path)?;
    let meta = file.metadata()?;
    if !meta.is_file() || meta.len() > limit {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "invalid settings file",
        ));
    }
    let mut bytes = Vec::new();
    file.take(limit + 1).read_to_end(&mut bytes)?;
    if bytes.len() as u64 > limit {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "settings exceed read limit",
        ));
    }
    Ok(bytes)
}

pub(super) fn read_ini(path: &Path) -> io::Result<String> {
    String::from_utf8(read_bounded(path, 1 << 20)?)
        .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))
}

impl SettingsSnapshot {
    /// Only the host can confirm a global shortcut, including scope changes
    /// and fallback registrations. Never feed this map back into hotkeys.ini.
    pub fn shortcut_for(&self, tool_key: &str) -> Vec<String> {
        self.effective_hotkeys
            .get(tool_key)
            .cloned()
            .unwrap_or_default()
    }

    /// Explicit host failures that still match the enabled, requested shortcut.
    pub fn external_conflicts(&self) -> Vec<&'static str> {
        self.conflicted_requests
            .iter()
            .filter_map(|(&name, keys)| self.matches_request(name, keys).then_some(name))
            .collect()
    }

    fn matches_request(&self, name: &str, requested: &[String]) -> bool {
        self.shortcut_enabled(name)
            && chord(requested)
                .is_some_and(|key| chord(&self.intended_shortcut_for(name)) == Some(key))
    }

    fn accepts_registration(&self, name: &str, actual: &[String]) -> bool {
        if !self.shortcut_enabled(name) || actual.is_empty() {
            return false;
        }
        let Some(registered) = chord(actual) else {
            return false;
        };
        let intended = chord(&self.intended_shortcut_for(name));
        intended == Some(registered)
            // Win+Shift+C may be registered as Ctrl+Alt+Shift+C.
            || (name == "color_picker" && intended == Some((b'C', 12)) && registered == (b'C', 7))
    }

    pub(crate) fn discard_superseded_shortcuts(&mut self) {
        let mut effective = std::mem::take(&mut self.effective_hotkeys);
        effective.retain(|name, keys| self.accepts_registration(name, keys));
        self.effective_hotkeys = effective;
        let mut requests = std::mem::take(&mut self.conflicted_requests);
        requests.retain(|name, keys| self.matches_request(name, keys));
        self.conflicted_requests = requests;
    }
}

impl SettingsStore {
    pub fn reload_hotkeys(&self, snapshot: &mut SettingsSnapshot) -> bool {
        let path = self.data_dir.join("hotkeys.effective.json");
        let bytes = read_bounded(&path, 131_072).unwrap_or_default();
        self.apply_hotkeys(snapshot, &bytes)
    }

    /// Return whether the report can acknowledge a pending settings change.
    pub(crate) fn apply_hotkeys(&self, snapshot: &mut SettingsSnapshot, bytes: &[u8]) -> bool {
        // A save and a queued event can cross. Validate against committed intent,
        // not an unsaved edit and never substitute intent for a registration.
        let mut report: BTreeMap<String, Vec<String>> =
            serde_json::from_slice(bytes).unwrap_or_default();
        let mut committed = SettingsSnapshot::default();
        let mut runtime = committed.enabled_tools.clone();
        runtime.extend(self.read_runtime_enabled_tools().unwrap_or_default());
        committed.enabled_tools = runtime.clone();
        match read_ini(&self.data_dir.join("hotkeys.ini")) {
            Ok(ini) => {
                hotkeys::import(&mut committed, &ini);
            }
            Err(err) if err.kind() == io::ErrorKind::NotFound => {}
            Err(_) => report.clear(),
        }
        // INI enabled=0 clears just that slot. Runtime flags also gate the
        // parent of a secondary shortcut, independently of its primary slot.
        let slots = std::mem::replace(&mut committed.enabled_tools, runtime);
        let mut current = !report.is_empty();
        let mut effective = BTreeMap::new();
        let mut conflicts = BTreeMap::new();
        for name in hotkeys::SECTIONS {
            let actual = report.remove(name).unwrap_or_default();
            let request = report
                .remove(&format!("@conflict:{name}"))
                .unwrap_or_default();
            if slots.get(name) == Some(&false) || !committed.shortcut_enabled(name) {
                current &= actual.is_empty() && request.is_empty();
                continue;
            }
            if committed.accepts_registration(name, &actual) {
                effective.insert(name.to_owned(), actual);
            } else if actual.is_empty() && committed.matches_request(name, &request) {
                conflicts.insert(name, request);
            } else if !actual.is_empty() || !request.is_empty() {
                current = false;
                // A late report for the old chord must not erase a newer
                // confirmation. An empty, unmarked slot still clears it.
                if let Some(keys) = snapshot.effective_hotkeys.get(name) {
                    if committed.accepts_registration(name, keys) {
                        effective.insert(name.to_owned(), keys.clone());
                    }
                }
                if let Some(keys) = snapshot.conflicted_requests.get(name) {
                    if committed.matches_request(name, keys) {
                        conflicts.insert(name, keys.clone());
                    }
                }
            }
        }
        snapshot.effective_hotkeys = effective;
        snapshot.conflicted_requests = conflicts;
        snapshot.discard_superseded_shortcuts();
        current
    }
}
