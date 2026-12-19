#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum SelectionActionId {
    ReviewSelection,
    CheckSourcesSelection,
    AskChatSelection,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SelectionActionContext {
    pub has_model: bool,
    pub has_ready_sources: bool,
    pub busy: bool,
    pub selected_chars: usize,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SelectionActionSpec {
    pub id: SelectionActionId,
    pub label: &'static str,
    pub icon: &'static str,
    pub description: &'static str,
    pub enabled: bool,
    pub disabled_reason: Option<&'static str>,
}

pub fn selection_actions(ctx: &SelectionActionContext) -> Vec<SelectionActionSpec> {
    let has_text = ctx.selected_chars > 0;
    let review_disabled = if !has_text {
        Some("Select some text first")
    } else if !ctx.has_model {
        Some("Connect a provider and select a model first")
    } else if ctx.busy {
        Some("A check is already running")
    } else {
        None
    };
    let sources_disabled = if !has_text {
        Some("Select some text first")
    } else if !ctx.has_model {
        Some("Connect a provider and select a model first")
    } else if !ctx.has_ready_sources {
        Some("Add sources in the Documents tab first")
    } else if ctx.busy {
        Some("A check is already running")
    } else {
        None
    };
    let chat_disabled = if !has_text { Some("Select some text first") } else { None };
    vec![
        SelectionActionSpec {
            id: SelectionActionId::ReviewSelection,
            label: "Review selection",
            icon: "pen",
            description: "Proofread only the highlighted passage",
            enabled: review_disabled.is_none(),
            disabled_reason: review_disabled,
        },
        SelectionActionSpec {
            id: SelectionActionId::CheckSourcesSelection,
            label: "Check sources",
            icon: "cite",
            description: "Verify claims in the highlighted passage against your sources",
            enabled: sources_disabled.is_none(),
            disabled_reason: sources_disabled,
        },
        SelectionActionSpec {
            id: SelectionActionId::AskChatSelection,
            label: "Ask in Chat",
            icon: "chat",
            description: "Quote the highlighted passage in the Chat composer",
            enabled: chat_disabled.is_none(),
            disabled_reason: chat_disabled,
        },
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn enables_and_disables_actions_from_context() {
        let ctx = SelectionActionContext { has_model: true, has_ready_sources: false, busy: false, selected_chars: 20 };
        let actions = selection_actions(&ctx);
        assert_eq!(actions.len(), 3);
        assert!(actions[0].enabled);
        assert!(!actions[1].enabled);
        assert!(actions[2].enabled);
    }
}
