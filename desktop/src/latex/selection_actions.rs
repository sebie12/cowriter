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

struct ActionRequirements {
    needs_model: bool,
    needs_ready_sources: bool,
    blocks_when_busy: bool,
}

fn disabled_reason(ctx: &SelectionActionContext, req: ActionRequirements) -> Option<&'static str> {
    if ctx.selected_chars == 0 {
        return Some("Select some text first");
    }
    if req.needs_model && !ctx.has_model {
        return Some("Connect a provider and select a model first");
    }
    if req.needs_ready_sources && !ctx.has_ready_sources {
        return Some("Add sources in the Documents tab first");
    }
    if req.blocks_when_busy && ctx.busy {
        return Some("A check is already running");
    }
    None
}

fn build_action(
    id: SelectionActionId,
    label: &'static str,
    icon: &'static str,
    description: &'static str,
    disabled_reason: Option<&'static str>,
) -> SelectionActionSpec {
    SelectionActionSpec { id, label, icon, description, enabled: disabled_reason.is_none(), disabled_reason }
}

pub fn selection_actions(ctx: &SelectionActionContext) -> Vec<SelectionActionSpec> {
    vec![
        build_action(
            SelectionActionId::ReviewSelection,
            "Review selection",
            "pen",
            "Proofread only the highlighted passage",
            disabled_reason(
                ctx,
                ActionRequirements { needs_model: true, needs_ready_sources: false, blocks_when_busy: true },
            ),
        ),
        build_action(
            SelectionActionId::CheckSourcesSelection,
            "Check sources",
            "cite",
            "Verify claims in the highlighted passage against your sources",
            disabled_reason(
                ctx,
                ActionRequirements { needs_model: true, needs_ready_sources: true, blocks_when_busy: true },
            ),
        ),
        build_action(
            SelectionActionId::AskChatSelection,
            "Ask in Chat",
            "chat",
            "Quote the highlighted passage in the Chat composer",
            disabled_reason(
                ctx,
                ActionRequirements { needs_model: false, needs_ready_sources: false, blocks_when_busy: false },
            ),
        ),
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn enables_and_disables_actions_from_context() {
        let empty = SelectionActionContext { has_model: true, has_ready_sources: true, busy: false, selected_chars: 0 };
        let empty_actions = selection_actions(&empty);
        assert_eq!(empty_actions.len(), 3);
        for action in &empty_actions {
            assert!(!action.enabled);
            assert_eq!(action.disabled_reason, Some("Select some text first"));
        }

        let no_model =
            SelectionActionContext { has_model: false, has_ready_sources: true, busy: false, selected_chars: 20 };
        let no_model_actions = selection_actions(&no_model);
        assert_eq!(no_model_actions[0].disabled_reason, Some("Connect a provider and select a model first"));
        assert_eq!(no_model_actions[1].disabled_reason, Some("Connect a provider and select a model first"));
        assert!(no_model_actions[2].enabled);

        let no_sources =
            SelectionActionContext { has_model: true, has_ready_sources: false, busy: false, selected_chars: 20 };
        let no_sources_actions = selection_actions(&no_sources);
        assert!(no_sources_actions[0].enabled);
        assert_eq!(no_sources_actions[1].disabled_reason, Some("Add sources in the Documents tab first"));
        assert!(no_sources_actions[2].enabled);

        let busy = SelectionActionContext { has_model: true, has_ready_sources: true, busy: true, selected_chars: 20 };
        let busy_actions = selection_actions(&busy);
        assert_eq!(busy_actions[0].disabled_reason, Some("A check is already running"));
        assert_eq!(busy_actions[1].disabled_reason, Some("A check is already running"));
        assert!(busy_actions[2].enabled);

        let ready =
            SelectionActionContext { has_model: true, has_ready_sources: true, busy: false, selected_chars: 20 };
        for action in selection_actions(&ready) {
            assert!(action.enabled);
            assert_eq!(action.disabled_reason, None);
        }
    }
}
