use crate::Preset;
use sysinfo::{ProcessRefreshKind, ProcessesToUpdate, System};

/// Scans currently running processes and returns the first matching Gaming preset ID
/// along with the matched executable name.
/// Uses `ProcessRefreshKind::nothing()` (process names only — skips CPU/RAM/disk/env queries).
pub struct ProcessWatcher {
    sys: System,
}

impl Default for ProcessWatcher {
    fn default() -> Self {
        Self::new()
    }
}

impl ProcessWatcher {
    pub fn new() -> Self {
        Self { sys: System::new() }
    }

    pub fn detect_matching_preset(&mut self, presets: &[Preset]) -> Option<(String, String)> {
        let rules: Vec<(String, Vec<String>)> = presets
            .iter()
            .filter(|p| p.process_match.iter().any(|m| !m.is_empty()))
            .map(|p| (p.id.clone(), p.process_match.clone()))
            .collect();
        self.detect_matching_rules(&rules)
    }

    /// Lightweight rule-based matcher designed to run completely outside any app mutex.
    pub fn detect_matching_rules(
        &mut self,
        rules: &[(String, Vec<String>)],
    ) -> Option<(String, String)> {
        if rules.is_empty() {
            return None;
        }
        self.sys.refresh_processes_specifics(
            ProcessesToUpdate::All,
            true,
            ProcessRefreshKind::nothing(),
        );

        for process in self.sys.processes().values() {
            let pname = process.name().to_string_lossy();
            for (preset_id, targets) in rules {
                for target in targets {
                    if target.is_empty() {
                        continue;
                    }
                    if pname.eq_ignore_ascii_case(target) {
                        return Some((preset_id.clone(), pname.into_owned()));
                    }
                }
            }
        }
        None
    }
}
