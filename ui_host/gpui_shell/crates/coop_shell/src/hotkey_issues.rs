// Purpose: Combine enabled duplicate bindings and confirmed host registration failures.
// Entry: HotkeyIssues::from_settings, CoopShellView::open_conflicts.
// Scope: Main shell, settings, sidebar and conflict detail dialog.
// Ownership: Shell UI owns the current issue list and diagnostic generation.
// Thread: UI updates only, background executor for on-demand Windows probes.
// Failure: Never infer an owner or conflict from a missing registration.

use super::{Context, CoopShellView, SettingsSnapshot, ShellDialog};
use crate::{
    hotkey_sources::{self, Source},
    hotkeys,
};
use std::{
    collections::HashMap,
    sync::{
        atomic::{AtomicBool, Ordering},
        Arc,
    },
};

type Binding = (u8, u8);

#[derive(Debug, PartialEq, Eq)]
struct Issue {
    name: &'static str,
    keys: Vec<String>,
    peers: Vec<String>,
    external: bool,
}

impl Issue {
    fn binding(&self) -> Option<Binding> {
        hotkeys::chord(&self.keys)
    }
}

fn collect_issues(settings: &SettingsSnapshot) -> Vec<Issue> {
    let internal = settings.detect_hotkey_conflicts();
    let external = settings.external_conflicts();
    hotkeys::SECTIONS
        .into_iter()
        .filter_map(|name| {
            let group = internal
                .iter()
                .find(|group| group.tool_keys.iter().any(|k| k == name));
            let external = external.contains(&name);
            if group.is_none() && !external {
                return None;
            }
            let peers = group
                .into_iter()
                .flat_map(|g| &g.tool_keys)
                .filter(|k| k.as_str() != name)
                .cloned()
                .collect();
            Some(Issue {
                name,
                keys: settings.intended_shortcut_for(name),
                peers,
                external,
            })
        })
        .collect()
}

#[derive(Default)]
pub(super) struct HotkeyIssues {
    items: Vec<Issue>,
    sources: HashMap<Binding, Source>,
    generation: u64,
    cancel: Arc<AtomicBool>,
    pub(super) dismissed: bool,
    pub(super) checking: bool,
    pub(super) error: Option<&'static str>,
}

impl HotkeyIssues {
    pub(super) fn from_settings(settings: &SettingsSnapshot) -> Self {
        Self {
            items: collect_issues(settings),
            ..Self::default()
        }
    }

    fn replace(&mut self, settings: &SettingsSnapshot) -> bool {
        let items = collect_issues(settings);
        if self.items == items {
            return false;
        }
        self.items = items;
        self.dismissed = false;
        self.sources.clear();
        self.generation = self.generation.wrapping_add(1);
        true
    }

    fn accept(&mut self, generation: u64, results: HashMap<Binding, Source>) -> bool {
        if generation != self.generation {
            return false;
        }
        self.sources = results;
        true
    }
}

pub(crate) struct ConflictRow {
    pub name: &'static str,
    pub label: String,
    pub keys: Vec<String>,
    pub reason: String,
    pub has_default: bool,
}

impl CoopShellView {
    pub(crate) fn has_hotkey_conflicts(&self) -> bool {
        !self.issues.items.is_empty()
    }

    pub(crate) fn checking_hotkeys(&self) -> bool {
        self.issues.checking
    }

    pub(crate) fn conflict_count(&self) -> usize {
        self.issues.items.len()
    }

    pub(crate) fn conflict_error(&self) -> Option<String> {
        self.issues.error.map(|key| self.i18n.text(key))
    }

    pub(crate) fn conflict_rows(&self) -> Vec<ConflictRow> {
        let defaults = SettingsSnapshot::default();
        self.issues
            .items
            .iter()
            .map(|issue| {
                let name = issue.name;
                let reason = if !issue.peers.is_empty() {
                    let names = issue
                        .peers
                        .iter()
                        .map(|key| self.shortcut_name(key))
                        .collect::<Vec<_>>();
                    self.i18n
                        .text("hotkeyIssue.internal")
                        .replace("{names}", &names.join(" / "))
                } else {
                    let binding = issue.binding();
                    match binding.and_then(|key| self.issues.sources.get(&key)) {
                        Some(Source::Reserved) => self.i18n.text("hotkeyIssue.reserved"),
                        Some(Source::Shortcut(label)) => self
                            .i18n
                            .text("hotkeyIssue.shortcut")
                            .replace("{name}", label),
                        Some(Source::Configured(label)) => self
                            .i18n
                            .text("hotkeyIssue.configured")
                            .replace("{name}", label),
                        Some(Source::Possible(label)) => self
                            .i18n
                            .text("hotkeyIssue.possible")
                            .replace("{name}", label),
                        None if binding.is_some() => self.i18n.text("hotkeyIssue.checking"),
                        _ => self.i18n.text("hotkeyIssue.unknown"),
                    }
                };
                ConflictRow {
                    name,
                    label: self.shortcut_name(name),
                    keys: issue.keys.clone(),
                    reason,
                    has_default: hotkeys::chord(&defaults.intended_shortcut_for(name))
                        .is_some_and(|default| Some(default) != issue.binding()),
                }
            })
            .collect()
    }

    pub(super) fn sync_issues(&mut self, cx: &mut Context<Self>) {
        if self.issues.replace(&self.settings) && self.dialog == Some(ShellDialog::Conflicts) {
            if self
                .edit_hotkey
                .is_some_and(|n| !self.issues.items.iter().any(|item| item.name == n))
            {
                self.edit_hotkey = None;
            }
            self.diagnose_conflicts(cx);
        }
    }

    pub(super) fn stop_diagnosis(&self) {
        self.issues.cancel.store(true, Ordering::Relaxed);
    }

    fn diagnose_conflicts(&mut self, cx: &mut Context<Self>) {
        self.stop_diagnosis();
        let keys: Vec<_> = self
            .issues
            .items
            .iter()
            .filter(|i| i.external && i.peers.is_empty())
            .filter_map(Issue::binding)
            .collect();
        self.issues.sources.clear();
        self.issues.generation = self.issues.generation.wrapping_add(1);
        let generation = self.issues.generation;
        if keys.is_empty() {
            return;
        }
        self.issues.cancel = Arc::default();
        let cancelled = self.issues.cancel.clone();
        cx.spawn(async move |this, cx| {
            let results = cx
                .background_executor()
                .spawn(async move { hotkey_sources::diagnose(&keys, &cancelled) })
                .await;
            let _ = this.update(cx, |this, cx| {
                if this.issues.accept(generation, results)
                    && this.dialog == Some(ShellDialog::Conflicts)
                {
                    cx.notify();
                }
            });
        })
        .detach();
    }

    pub(crate) fn open_conflicts(&mut self, cx: &mut Context<Self>) {
        self.issues.error = None;
        self.show_dialog(ShellDialog::Conflicts, cx);
        self.diagnose_conflicts(cx);
    }

    pub(crate) fn dismiss_conflict_banner(&mut self, cx: &mut Context<Self>) {
        self.issues.dismissed = true;
        cx.notify();
    }

    pub(crate) fn recheck_conflicts(&mut self, cx: &mut Context<Self>) {
        self.edit_hotkey = None;
        self.issues.error = None;
        if self.hosted {
            self.settings_revision = self.settings_revision.wrapping_add(1);
            self.await_hotkey_publish(cx);
            self.request_settings_reload(self.settings_revision, cx);
        } else {
            self.store.reload_hotkeys(&mut self.settings);
            self.issues.replace(&self.settings);
        }
        self.diagnose_conflicts(cx);
        cx.notify();
    }

    pub(crate) fn cancel_recording(&mut self, cx: &mut Context<Self>) {
        self.edit_hotkey = None;
        self.modifier_tap = None;
        self.issues.error = None;
        cx.notify();
    }

    pub(crate) fn reset_conflict(&mut self, name: &'static str, cx: &mut Context<Self>) {
        self.edit_hotkey = None;
        let keys = SettingsSnapshot::default().intended_shortcut_for(name);
        self.persist_edit(cx, |s| s.set_shortcut(name, keys));
    }

    pub(crate) fn disable_conflict(&mut self, name: &'static str, cx: &mut Context<Self>) {
        self.edit_hotkey = None;
        self.persist_edit(cx, |s| s.set_shortcut(name, Vec::new()));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::i18n::{I18nCatalog, LOCALE_SPECS};
    use crate::settings_store::SettingsStore;

    #[test]
    fn internal_duplicates_identify_every_other_enabled_feature() {
        let mut settings = SettingsSnapshot::default();
        for name in ["pin", "snip", "clipboard"] {
            settings.set_shortcut(name, vec!["Alt".into(), "V".into()]);
        }
        let mut issues = HotkeyIssues::from_settings(&settings);
        assert_eq!(issues.items.len(), 3);
        let clipboard = issues.items.iter().find(|i| i.name == "clipboard").unwrap();
        assert_eq!(clipboard.peers, ["pin", "snip"]);
        issues.dismissed = true;
        assert!(!issues.replace(&settings));
        assert!(issues.dismissed);
        settings.enabled_tools.insert("pin".into(), false);
        assert!(issues.replace(&settings));
        assert!(!issues.dismissed);
        assert_eq!(issues.items.len(), 2);
        settings.set_shortcut("snip", vec![]);
        assert!(issues.replace(&settings));
        assert!(issues.items.is_empty());
        assert!(settings.tool_enabled("snip"));
    }

    #[test]
    fn host_conflict_rebind_rejects_late_owner_and_old_chord() {
        let sandbox = crate::test_temp_dir().join(format!("issue-rebind-{}", std::process::id()));
        std::fs::create_dir_all(&sandbox).unwrap();
        let store = SettingsStore::detect(Some(&sandbox));
        let mut settings = SettingsSnapshot::default();
        store.save(&settings).unwrap();
        let conflict = br#"{"clipboard":[],"@conflict:clipboard":["Alt","V"]}"#;
        store.apply_hotkeys(&mut settings, conflict);
        let mut issues = HotkeyIssues::from_settings(&settings);
        let old = issues.generation;
        assert_eq!(issues.items.len(), 1);
        assert_eq!(issues.items[0].binding(), Some((b'V', 1)));
        assert!(issues.items[0].external);
        assert!(store
            .save_edit(&mut settings, |s| {
                s.set_shortcut("clipboard", vec!["Ctrl".into(), "F23".into()]);
            })
            .unwrap());
        assert!(issues.replace(&settings));
        assert!(!issues.accept(old, HashMap::from([((b'V', 1), Source::Reserved)])));
        assert!(issues.sources.is_empty());
        store.apply_hotkeys(&mut settings, br#"{"clipboard":["Ctrl","F23"]}"#);
        store.apply_hotkeys(&mut settings, conflict);
        assert!(!issues.replace(&settings));
        assert!(issues.items.is_empty());
        assert_eq!(settings.shortcut_for("clipboard"), ["Ctrl", "F23"]);
        assert_eq!(
            store.load().intended_shortcut_for("clipboard"),
            ["Ctrl", "F23"]
        );
        std::fs::remove_dir_all(sandbox).unwrap();
    }

    #[test]
    fn all_diagnostic_templates_have_the_expected_substitutions() {
        for spec in LOCALE_SPECS {
            let catalog = I18nCatalog::load(spec.code);
            for (key, placeholder) in [
                ("hotkeyIssue.internal", "{names}"),
                ("hotkeyIssue.possible", "{name}"),
                ("hotkeyIssue.configured", "{name}"),
                ("hotkeyIssue.shortcut", "{name}"),
                ("hotkeyIssue.count", "{count}"),
            ] {
                let text = catalog.text(key);
                assert_eq!(text.matches(placeholder).count(), 1, "{} {key}", spec.code);
                assert!(!text.contains("{{"), "{} {key}", spec.code);
            }
        }
    }
}
