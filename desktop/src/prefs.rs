//! Small UI preferences kept between runs: the web app's localStorage keys
//! (`cowriter.chat-preferences.v1`, `cowriter.chat-stats-open.v1`,
//! `cowriter.sidebar-collapsed.v1`, `cowriter.zoom`) in one JSON file.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};

/// The zoom levels offered by Mod +/-, as in `hooks/useAppZoom.ts`.
pub const ZOOM_STEPS: [f32; 11] = [0.5, 0.67, 0.75, 0.8, 0.9, 1.0, 1.1, 1.25, 1.5, 1.75, 2.0];

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Prefs {
    /// The connection chat and proofreading use.
    pub active_connection_id: Option<i64>,
    /// The chosen model per connection id.
    pub model_by_connection_id: BTreeMap<String, String>,
    pub chat_stats_open: bool,
    /// Only applies to wide windows; narrow ones collapse automatically.
    pub sidebar_collapsed: bool,
    pub zoom: f32,
    pub theme: crate::theme::ThemeChoice,
    pub editor_theme: crate::theme::EditorThemeChoice,
}

impl Default for Prefs {
    fn default() -> Self {
        Self {
            active_connection_id: None,
            model_by_connection_id: BTreeMap::new(),
            chat_stats_open: false,
            sidebar_collapsed: false,
            zoom: 1.0,
            theme: crate::theme::ThemeChoice::System,
            editor_theme: crate::theme::EditorThemeChoice::White,
        }
    }
}

impl Prefs {
    /// `~/.config/cowriter/desktop-prefs.json` (or the OS equivalent).
    pub fn default_path() -> Option<PathBuf> {
        dirs::config_dir().map(|dir| dir.join("cowriter").join("desktop-prefs.json"))
    }

    /// Loads preferences, dropping values that aren't valid (like the web
    /// app's `loadChatPreferences`). A missing or broken file gives defaults.
    pub fn load(path: &Path) -> Self {
        let mut prefs: Prefs =
            std::fs::read_to_string(path).ok().and_then(|text| serde_json::from_str(&text).ok()).unwrap_or_default();
        prefs.sanitize();
        prefs
    }

    fn sanitize(&mut self) {
        if self.active_connection_id.is_some_and(|id| id <= 0) {
            self.active_connection_id = None;
        }
        self.model_by_connection_id.retain(|connection, model| {
            !connection.is_empty() && connection.bytes().all(|b| b.is_ascii_digit()) && !model.is_empty()
        });
        if !ZOOM_STEPS.iter().any(|step| (step - self.zoom).abs() < 1e-3) {
            self.zoom = 1.0;
        }
    }

    /// Writes atomically; failures are ignored, so preferences still last
    /// for this session when the config dir isn't writable.
    pub fn save(&self, path: &Path) {
        let Ok(text) = serde_json::to_string_pretty(self) else { return };
        if let Some(dir) = path.parent() {
            let _ = std::fs::create_dir_all(dir);
        }
        let temp = path.with_extension("json.tmp");
        if std::fs::write(&temp, text).is_ok() {
            let _ = std::fs::rename(&temp, path);
        }
    }

    /// The next zoom step in or out, or the reset level.
    pub fn zoom_step(current: f32, direction: i8) -> f32 {
        let index = ZOOM_STEPS.iter().position(|step| (step - current).abs() < 1e-3).unwrap_or(5);
        match direction {
            0 => 1.0,
            d if d > 0 => ZOOM_STEPS[(index + 1).min(ZOOM_STEPS.len() - 1)],
            _ => ZOOM_STEPS[index.saturating_sub(1)],
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn drops_invalid_values() {
        let dir = std::env::temp_dir().join(format!("cowriter-prefs-{}", std::process::id()));
        let path = dir.join("prefs.json");
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(
            &path,
            r#"{"active_connection_id": -2, "model_by_connection_id": {"3": "qwen", "x": "a", "4": ""}, "zoom": 1.3}"#,
        )
        .unwrap();
        let prefs = Prefs::load(&path);
        assert_eq!(prefs.active_connection_id, None);
        assert_eq!(prefs.model_by_connection_id.len(), 1);
        assert_eq!(prefs.zoom, 1.0);
        prefs.save(&path);
        assert_eq!(Prefs::load(&path), prefs);
        std::fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn broken_file_gives_defaults() {
        let path = std::env::temp_dir().join("cowriter-prefs-missing/none.json");
        assert_eq!(Prefs::load(&path), Prefs::default());
    }

    #[test]
    fn zoom_steps() {
        assert_eq!(Prefs::zoom_step(1.0, 1), 1.1);
        assert_eq!(Prefs::zoom_step(2.0, 1), 2.0);
        assert_eq!(Prefs::zoom_step(0.5, -1), 0.5);
        assert_eq!(Prefs::zoom_step(1.5, 0), 1.0);
    }
}
