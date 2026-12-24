//! App-wide keyboard shortcuts: Cmd on macOS, Ctrl elsewhere.

use gpui_kit::{App, KeyBinding, actions};

actions!(
    cowriter,
    [
        NewProject,
        OpenSettings,
        ToggleSidebar,
        ShowWork,
        ShowDocuments,
        ShowChat,
        ShowMemories,
        ShowInstructions,
        ShowCitations,
        ZoomIn,
        ZoomOut,
        ZoomReset,
        Dismiss,
        AddSources,
        SaveInstructions,
        FocusNext,
        FocusPrev,
        MenuNext,
        MenuPrev,
        MenuFirst,
        MenuLast,
        MenuLeave,
        ListNext,
        ListPrev,
        ListFirst,
        ListLast,
    ]
);

/// The key context of an open menu: arrows, Home and End move between its items.
pub const MENU_CONTEXT: &str = "Menu";
/// The key context of the start screen's project list: arrows, Home and End move between projects.
pub const LIST_CONTEXT: &str = "ProjectList";

/// The key context of the root view; the bindings only apply inside it.
pub const ROOT_CONTEXT: &str = "Cowriter";

/// A keystroke with the platform's shortcut modifier.
macro_rules! m {
    ($key:literal) => {
        if cfg!(target_os = "macos") { concat!("cmd-", $key) } else { concat!("ctrl-", $key) }
    };
}

pub fn bind_keys(cx: &mut App) {
    let context = Some(ROOT_CONTEXT);
    cx.bind_keys([
        KeyBinding::new(m!("n"), NewProject, context),
        KeyBinding::new(m!(","), OpenSettings, context),
        KeyBinding::new(m!("\\"), ToggleSidebar, context),
        KeyBinding::new(m!("1"), ShowWork, context),
        KeyBinding::new(m!("2"), ShowDocuments, context),
        KeyBinding::new(m!("3"), ShowChat, context),
        KeyBinding::new(m!("4"), ShowMemories, context),
        KeyBinding::new(m!("5"), ShowInstructions, context),
        KeyBinding::new(m!("6"), ShowCitations, context),
        KeyBinding::new(m!("="), ZoomIn, context),
        KeyBinding::new(m!("+"), ZoomIn, context),
        KeyBinding::new(m!("shift-="), ZoomIn, context),
        KeyBinding::new(m!("-"), ZoomOut, context),
        KeyBinding::new(m!("0"), ZoomReset, context),
        KeyBinding::new("escape", Dismiss, context),
        KeyBinding::new(m!("o"), AddSources, context),
        KeyBinding::new(m!("s"), SaveInstructions, context),
        KeyBinding::new("tab", FocusNext, context),
        KeyBinding::new("shift-tab", FocusPrev, context),
        KeyBinding::new("down", MenuNext, Some(MENU_CONTEXT)),
        KeyBinding::new("up", MenuPrev, Some(MENU_CONTEXT)),
        KeyBinding::new("home", MenuFirst, Some(MENU_CONTEXT)),
        KeyBinding::new("end", MenuLast, Some(MENU_CONTEXT)),
        KeyBinding::new("down", ListNext, Some(LIST_CONTEXT)),
        KeyBinding::new("up", ListPrev, Some(LIST_CONTEXT)),
        KeyBinding::new("home", ListFirst, Some(LIST_CONTEXT)),
        KeyBinding::new("end", ListLast, Some(LIST_CONTEXT)),
        // Tab leaves a menu and closes it, as the web popovers do.
        KeyBinding::new("tab", MenuLeave, Some(MENU_CONTEXT)),
        KeyBinding::new("shift-tab", MenuLeave, Some(MENU_CONTEXT)),
    ]);
}
