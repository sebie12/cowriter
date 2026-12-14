//! The project's tabs, in sidebar order; Ctrl+1…6 follow this order too
//! (`components/projectViews.ts`).

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum ProjectView {
    Work,
    Documents,
    Chat,
    Memories,
    Instructions,
    Citations,
}

impl ProjectView {
    pub const ALL: [ProjectView; 6] =
        [Self::Work, Self::Documents, Self::Chat, Self::Memories, Self::Instructions, Self::Citations];

    pub fn label(self) -> &'static str {
        match self {
            Self::Work => "Work",
            Self::Documents => "Documents",
            Self::Chat => "Chat",
            Self::Memories => "Memories",
            Self::Instructions => "Instructions",
            Self::Citations => "Citations",
        }
    }

    pub fn description(self) -> &'static str {
        match self {
            Self::Work => "Your draft, with proofreading",
            Self::Documents => "The sources you cite, read page by page",
            Self::Chat => "Ask about your sources and draft",
            Self::Memories => "What the assistant remembers about this project",
            Self::Instructions => "How the chat and proofreader should write",
            Self::Citations => "Claims in your writing and the sources that back them",
        }
    }

    pub fn icon(self) -> &'static str {
        match self {
            Self::Work => "pen",
            Self::Documents => "file",
            Self::Chat => "chat",
            Self::Memories => "notebook",
            Self::Instructions => "brief",
            Self::Citations => "cite",
        }
    }

    /// The digit of its Ctrl/Cmd shortcut.
    pub fn number(self) -> usize {
        Self::ALL.iter().position(|view| *view == self).unwrap_or(0) + 1
    }
}

/// Live work behind a tab, shown while another tab is open.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TabStatus {
    pub tone: TabTone,
    /// Shown beside the label; `None` for states without a count.
    pub count: Option<usize>,
    /// Said with the tab's name, e.g. "2 reading".
    pub label: String,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TabTone {
    Running,
    Failed,
    Unsaved,
}
