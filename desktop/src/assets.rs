//! Bundled assets: Cowriter's icons and images, layered over GPUI Kit's
//! icon set (which its components draw), and the bundled fonts.

use std::borrow::Cow;

use gpui_kit::{AssetSource, Result, SharedString};

macro_rules! embedded {
    ($($path:literal),* $(,)?) => {
        &[$(($path, include_bytes!(concat!(env!("CARGO_MANIFEST_DIR"), "/assets/", $path)) as &[u8])),*]
    };
}

/// Cowriter's own files, served as `cowriter/<path under assets/>` so they
/// never shadow GPUI Kit's icons of the same name.
static FILES: &[(&str, &[u8])] = embedded![
    "icons/appearance.svg",
    "icons/back.svg",
    "icons/brief.svg",
    "icons/chat.svg",
    "icons/check.svg",
    "icons/chevron-down.svg",
    "icons/chevron-right.svg",
    "icons/chevron-up-down.svg",
    "icons/cite.svg",
    "icons/close.svg",
    "icons/cloud.svg",
    "icons/copy.svg",
    "icons/data.svg",
    "icons/file.svg",
    "icons/folder.svg",
    "icons/folder-plus.svg",
    "icons/help.svg",
    "icons/local.svg",
    "icons/notebook.svg",
    "icons/panel.svg",
    "icons/pen.svg",
    "icons/plus.svg",
    "icons/projects.svg",
    "icons/quill-mark.svg",
    "icons/refresh.svg",
    "icons/search.svg",
    "icons/send.svg",
    "icons/settings.svg",
    "icons/stats.svg",
    "icons/status-failed.svg",
    "icons/status-ready.svg",
    "icons/status-running.svg",
    "icons/status-warning.svg",
    "icons/tool.svg",
    "icons/warning.svg",
    "icons/window-close.svg",
    "icons/window-maximize.svg",
    "icons/window-minimize.svg",
    "icons/window-restore.svg",
    "images/cowriter_pet.svg",
    "images/ollama_icon.svg",
];

/// SN Pro (UI), Atkinson Hyperlegible (chat and draft), Miniver (wordmark).
static FONTS: &[&[u8]] = &[
    include_bytes!("../assets/fonts/sn-pro/SNPro-Regular.ttf"),
    include_bytes!("../assets/fonts/sn-pro/SNPro-Italic.ttf"),
    include_bytes!("../assets/fonts/sn-pro/SNPro-Medium.ttf"),
    include_bytes!("../assets/fonts/sn-pro/SNPro-MediumItalic.ttf"),
    include_bytes!("../assets/fonts/sn-pro/SNPro-SemiBold.ttf"),
    include_bytes!("../assets/fonts/sn-pro/SNPro-SemiBoldItalic.ttf"),
    include_bytes!("../assets/fonts/sn-pro/SNPro-Bold.ttf"),
    include_bytes!("../assets/fonts/sn-pro/SNPro-BoldItalic.ttf"),
    include_bytes!("../assets/fonts/atkinson-hyperlegible/AtkinsonHyperlegible-Regular.ttf"),
    include_bytes!("../assets/fonts/atkinson-hyperlegible/AtkinsonHyperlegible-Italic.ttf"),
    include_bytes!("../assets/fonts/atkinson-hyperlegible/AtkinsonHyperlegible-Bold.ttf"),
    include_bytes!("../assets/fonts/atkinson-hyperlegible/AtkinsonHyperlegible-BoldItalic.ttf"),
    include_bytes!("../assets/fonts/miniver/Miniver-Regular.ttf"),
];

pub fn fonts() -> Vec<Cow<'static, [u8]>> {
    FONTS.iter().map(|font| Cow::Borrowed(*font)).collect()
}

const PREFIX: &str = "cowriter/";

/// The path of one of Cowriter's icons, e.g. `icon_path("settings")`.
pub fn icon_path(name: &str) -> SharedString {
    format!("{PREFIX}icons/{name}.svg").into()
}

pub struct Assets;

impl AssetSource for Assets {
    fn load(&self, path: &str) -> Result<Option<Cow<'static, [u8]>>> {
        if let Some(own) = path.strip_prefix(PREFIX) {
            return Ok(FILES.iter().find(|(name, _)| *name == own).map(|(_, bytes)| Cow::Borrowed(*bytes)));
        }
        gpui_kit::assets::Assets.load(path)
    }

    fn list(&self, path: &str) -> Result<Vec<SharedString>> {
        let mut names: Vec<SharedString> = FILES
            .iter()
            .map(|(name, _)| format!("{PREFIX}{name}"))
            .filter(|name| name.starts_with(path))
            .map(SharedString::from)
            .collect();
        names.extend(gpui_kit::assets::Assets.list(path)?);
        Ok(names)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn serves_own_icons_and_falls_back() {
        let svg = Assets.load(&icon_path("window-close")).unwrap().unwrap();
        assert!(std::str::from_utf8(&svg).unwrap().starts_with("<svg"));
        assert!(Assets.load(&icon_path("no-such-icon")).unwrap().is_none());
    }
}
