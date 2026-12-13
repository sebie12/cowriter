//! Which connection and model the chat uses: the selection rules from the
//! web app's `App.tsx`, kept free of UI so they can be tested.

use crate::api::{ConnectionStatus, ProviderConnection, ProviderModel, SupportedProvider};

/// Connected connections of providers that support chat, oldest first.
pub fn chat_connections<'a>(
    providers: &[SupportedProvider],
    connections: &'a [ProviderConnection],
) -> Vec<&'a ProviderConnection> {
    let mut connected: Vec<&ProviderConnection> = connections
        .iter()
        .filter(|connection| connection.status == ConnectionStatus::Connected)
        .filter(|connection| providers.iter().any(|p| p.chat_supported && p.id == connection.provider_id))
        .collect();
    connected.sort_by_key(|connection| connection.id);
    connected
}

/// Keeps the current connection while it is still connected. Otherwise a
/// replaced connection (a new API key) keeps the same provider in use, and
/// failing that the oldest connection is used.
pub fn choose_connection(
    current: Option<i64>,
    connected: &[&ProviderConnection],
    last_provider: Option<&str>,
) -> Option<i64> {
    if let Some(current) = current
        && connected.iter().any(|connection| connection.id == current)
    {
        return Some(current);
    }
    connected
        .iter()
        .find(|connection| Some(connection.provider_id.as_str()) == last_provider)
        .or(connected.first())
        .map(|connection| connection.id)
}

/// Keeps the saved model when the connection still offers it. Otherwise it
/// never defaults by list order (Ollama may list an OCR model first): it
/// takes the first model that can use tools, which chat and proofreading need.
pub fn choose_model(models: &[ProviderModel], saved: Option<&str>) -> Option<String> {
    if let Some(saved) = saved
        && models.iter().any(|model| model.id == saved)
    {
        return Some(saved.to_owned());
    }
    models.iter().find(|model| model.can_use_tools()).or(models.first()).map(|model| model.id.clone())
}

/// What the sidebar and the start screen say about the chat model.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ModelSummary {
    /// The full model id, for tooltips.
    pub id: String,
    /// The last path segment, e.g. `qwen3:4b` for `hf.co/org/qwen3:4b`.
    pub name: String,
    /// Runs on this computer (Ollama).
    pub local: bool,
    /// The model can't use tools, so chat and proofreading won't work.
    pub no_tools: bool,
}

impl ModelSummary {
    pub fn new(connection: &ProviderConnection, model_id: &str, models: &[ProviderModel]) -> Self {
        let name = model_id.rsplit('/').next().filter(|name| !name.is_empty()).unwrap_or(model_id);
        Self {
            id: model_id.to_owned(),
            name: name.to_owned(),
            local: connection.provider_id == "ollama",
            no_tools: models.iter().any(|model| model.id == model_id && !model.can_use_tools()),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn connection(id: i64, provider: &str, status: ConnectionStatus) -> ProviderConnection {
        ProviderConnection {
            id,
            provider_id: provider.into(),
            auth_type: "api_key".into(),
            account_label: String::new(),
            endpoint_url: None,
            created_at: None,
            updated_at: None,
            status,
        }
    }

    fn provider(id: &str, chat: bool) -> SupportedProvider {
        SupportedProvider {
            id: id.into(),
            name: id.into(),
            description: None,
            auth_methods: vec![],
            chat_supported: chat,
        }
    }

    fn model(id: &str, capabilities: Option<&[&str]>) -> ProviderModel {
        ProviderModel {
            id: id.into(),
            name: None,
            provider_id: "ollama".into(),
            capabilities: capabilities.map(|caps| caps.iter().map(|cap| cap.to_string()).collect()),
            parameter_size: None,
        }
    }

    #[test]
    fn filters_and_orders_chat_connections() {
        let providers = [provider("ollama", true), provider("embedder", false)];
        let connections = [
            connection(5, "ollama", ConnectionStatus::Connected),
            connection(2, "ollama", ConnectionStatus::Connected),
            connection(3, "ollama", ConnectionStatus::Error),
            connection(1, "embedder", ConnectionStatus::Connected),
        ];
        let ids: Vec<i64> = chat_connections(&providers, &connections).iter().map(|c| c.id).collect();
        assert_eq!(ids, [2, 5]);
    }

    #[test]
    fn connection_choice_follows_provider() {
        let a = connection(2, "ollama", ConnectionStatus::Connected);
        let b = connection(7, "openai", ConnectionStatus::Connected);
        let connected = [&a, &b];
        assert_eq!(choose_connection(Some(7), &connected, None), Some(7));
        assert_eq!(choose_connection(Some(4), &connected, Some("openai")), Some(7));
        assert_eq!(choose_connection(Some(4), &connected, Some("gemini")), Some(2));
        assert_eq!(choose_connection(None, &[], None), None);
    }

    #[test]
    fn model_choice_prefers_saved_then_tools() {
        let models = [model("ocr", Some(&["vision"])), model("qwen", Some(&["tools"]))];
        assert_eq!(choose_model(&models, Some("ocr")).as_deref(), Some("ocr"));
        assert_eq!(choose_model(&models, Some("gone")).as_deref(), Some("qwen"));
        assert_eq!(choose_model(&models[..1], None).as_deref(), Some("ocr"));
        assert_eq!(choose_model(&[], None), None);
    }

    #[test]
    fn summary_names_and_flags() {
        let ollama = connection(1, "ollama", ConnectionStatus::Connected);
        let models = [model("hf.co/org/ocr:q4", Some(&["vision"]))];
        let summary = ModelSummary::new(&ollama, "hf.co/org/ocr:q4", &models);
        assert_eq!(summary.name, "ocr:q4");
        assert!(summary.local && summary.no_tools);
    }
}
