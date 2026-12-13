//! What Settings says about providers and models: the rules and wording from
//! the web app's `AiSettings.tsx`, `ProviderAuthPanel.tsx` and its steps,
//! kept free of UI so they can be tested.

use crate::api::{ConnectableAuthMethod, ConnectionStatus, ProviderConnection, ProviderModel, SupportedProvider};

/// The Ollama address the server step starts from.
pub const DEFAULT_OLLAMA_SERVER_URL: &str = "http://127.0.0.1:11434";

/// Where a provider runs and what that means for the student's text.
pub struct Place {
    pub local: bool,
    pub privacy: String,
}

pub fn place_of(provider: &SupportedProvider) -> Place {
    match provider.id.as_str() {
        "ollama" => Place { local: true, privacy: "Nothing you write leaves this computer.".into() },
        "openai" => Place {
            local: false,
            privacy: "Your messages and sources are sent to OpenAI and billed to your account.".into(),
        },
        _ => Place { local: false, privacy: format!("Your messages and sources are sent to {}.", provider.name) },
    }
}

/// The provider's connected connection, oldest first.
pub fn connection_for<'a>(provider_id: &str, connections: &'a [ProviderConnection]) -> Option<&'a ProviderConnection> {
    connections
        .iter()
        .filter(|c| c.provider_id == provider_id && c.status == ConnectionStatus::Connected)
        .min_by_key(|c| c.id)
}

/// Ollama names Hugging Face models `hf.co/<org>/<repo>:<tag>`; the org adds nothing.
pub fn display_model_name(model: &ProviderModel) -> String {
    let name = model.name.as_deref().unwrap_or(&model.id);
    if let Some(rest) = name.strip_prefix("hf.co/")
        && let Some(slash) = rest.find('/')
        && slash > 0
    {
        return rest[slash + 1..].to_owned();
    }
    name.to_owned()
}

/// The model list as Settings shows it: models that can use tools, with a
/// chosen model that can't kept in view (with its warning); the rest fold away.
pub struct ModelGroups<'a> {
    pub shown: Vec<&'a ProviderModel>,
    pub folded: Vec<&'a ProviderModel>,
    pub usable: usize,
    pub selected_no_tools: bool,
}

pub fn group_models<'a>(models: &'a [ProviderModel], selected: Option<&str>) -> ModelGroups<'a> {
    let selected_no_tools = models.iter().find(|m| Some(m.id.as_str()) == selected && !m.can_use_tools());
    let usable: Vec<&ProviderModel> = models.iter().filter(|m| m.can_use_tools()).collect();
    let folded = models
        .iter()
        .filter(|m| !m.can_use_tools() && Some(m.id.as_str()) != selected_no_tools.map(|s| s.id.as_str()))
        .collect();
    let usable_count = usable.len();
    let shown = selected_no_tools.into_iter().chain(usable).collect();
    ModelGroups { shown, folded, usable: usable_count, selected_no_tools: selected_no_tools.is_some() }
}

/// The ways to connect the app can carry out (`local` only for Ollama).
pub fn connectable_methods(provider: &SupportedProvider) -> Vec<ConnectableAuthMethod> {
    provider.auth_methods.iter().filter_map(|method| connectable(method, &provider.id)).collect()
}

pub fn connectable(method: &str, provider_id: &str) -> Option<ConnectableAuthMethod> {
    match method {
        "api_key" => Some(ConnectableAuthMethod::ApiKey),
        "oauth" => Some(ConnectableAuthMethod::OAuth),
        "local" if provider_id == "ollama" => Some(ConnectableAuthMethod::Local),
        _ => None,
    }
}

pub fn auth_method_label(method: &str) -> String {
    match method {
        "api_key" => "API key".into(),
        "oauth" => "Sign in with Google".into(),
        "local" => "Local server".into(),
        other => title_case(other, '_'),
    }
}

pub fn auth_method_description(method: ConnectableAuthMethod) -> &'static str {
    match method {
        ConnectableAuthMethod::ApiKey => "Use a key created in your provider account.",
        ConnectableAuthMethod::OAuth => "Sign in to your Google account in your browser.",
        ConnectableAuthMethod::Local => "Connect to an Ollama server on this computer. No credentials required.",
    }
}

fn title_case(text: &str, separator: char) -> String {
    text.split(separator)
        .filter(|part| !part.is_empty())
        .map(|part| {
            let mut chars = part.chars();
            chars.next().map(|first| first.to_uppercase().chain(chars).collect::<String>()).unwrap_or_default()
        })
        .collect::<Vec<_>>()
        .join(" ")
}

pub fn is_local(provider: &SupportedProvider) -> bool {
    provider.auth_methods.iter().any(|method| method == "local")
}

/// The provider card's button once connected.
pub fn manage_label(provider: &SupportedProvider, connection: &ProviderConnection) -> &'static str {
    if is_local(provider) {
        "Configure"
    } else if connection.auth_type == "api_key" {
        "Change key"
    } else {
        "Manage"
    }
}

/// The connect panel's title.
pub fn panel_title(
    provider: &SupportedProvider,
    connection: Option<&ProviderConnection>,
    method: Option<ConnectableAuthMethod>,
) -> String {
    match connection {
        None => format!("Connect {}", provider.name),
        Some(c) if method == Some(ConnectableAuthMethod::ApiKey) || c.auth_type == "api_key" => {
            format!("{} API key", provider.name)
        }
        Some(_) if is_local(provider) => format!("{} server", provider.name),
        Some(_) => format!("{} account", provider.name),
    }
}

/// The account a sign-in happens with: Google for Gemini.
pub fn oauth_provider_name(provider_name: &str) -> String {
    let lower = provider_name.to_lowercase();
    if lower.contains("google") || lower.contains("gemini") { "Google".into() } else { provider_name.to_owned() }
}

/// Where to create a key, for providers Cowriter knows: (url, label).
pub fn key_help(provider_id: &str) -> Option<(&'static str, &'static str)> {
    (provider_id == "openai").then_some(("https://platform.openai.com/api-keys", "platform.openai.com/api-keys"))
}

/// What disconnecting means, for the confirm.
pub fn disconnect_consequence(provider: &SupportedProvider) -> String {
    if is_local(provider) {
        format!("Cowriter stops using this {0} server. Your models stay installed in {0}.", provider.name)
    } else {
        format!("Cowriter deletes your {0} key from this computer and stops sending anything to {0}.", provider.name)
    }
}

/// Checks an Ollama address the way `ServerUrlStep.tsx` does with `new URL`:
/// HTTP(S), no credentials, a loopback host, and nothing after the port.
pub fn validate_server_url(value: &str) -> Result<(), &'static str> {
    const INVALID: &str = "Enter a valid server URL.";
    let (scheme, rest) = value.split_once("://").ok_or(INVALID)?;
    if !scheme.eq_ignore_ascii_case("http") && !scheme.eq_ignore_ascii_case("https") {
        return if scheme.is_empty() || !scheme.chars().all(|c| c.is_ascii_alphanumeric() || "+-.".contains(c)) {
            Err(INVALID)
        } else {
            Err("Use an HTTP or HTTPS URL.")
        };
    }
    let end = rest.find(['/', '?', '#']).unwrap_or(rest.len());
    let (authority, tail) = rest.split_at(end);
    if authority.contains('@') {
        return Err("Do not include credentials in the server URL.");
    }
    let (host, port) = if let Some(inner) = authority.strip_prefix('[') {
        let close = inner.find(']').ok_or(INVALID)?;
        (&authority[..close + 2], &inner[close + 1..])
    } else {
        match authority.rfind(':') {
            Some(colon) => (&authority[..colon], &authority[colon..]),
            None => (authority, ""),
        }
    };
    if host.is_empty() {
        return Err(INVALID);
    }
    if let Some(digits) = port.strip_prefix(':') {
        if !digits.is_empty()
            && (!digits.chars().all(|c| c.is_ascii_digit()) || digits.parse::<u32>().map_or(true, |p| p > 65535))
        {
            return Err(INVALID);
        }
    } else if !port.is_empty() {
        return Err(INVALID);
    }
    let host = host.to_ascii_lowercase();
    let parts: Vec<&str> = host.split('.').collect();
    let ipv4_loopback = parts.len() == 4
        && parts[0] == "127"
        && parts.iter().all(|p| {
            !p.is_empty()
                && p.len() <= 3
                && p.chars().all(|c| c.is_ascii_digit())
                && p.parse::<u32>().is_ok_and(|n| n <= 255)
        });
    if host != "localhost" && host != "[::1]" && !ipv4_loopback {
        return Err("Use an Ollama server running on this computer.");
    }
    if !(tail.is_empty() || tail == "/") {
        return Err("Enter only the server address, without a path, query, or fragment.");
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn model(id: &str, tools: bool) -> ProviderModel {
        ProviderModel {
            id: id.into(),
            name: None,
            provider_id: "ollama".into(),
            capabilities: Some(if tools { vec!["tools".into()] } else { vec!["vision".into()] }),
            parameter_size: None,
        }
    }

    fn provider(id: &str, methods: &[&str]) -> SupportedProvider {
        SupportedProvider {
            id: id.into(),
            name: "Name".into(),
            description: None,
            auth_methods: methods.iter().map(|m| m.to_string()).collect(),
            chat_supported: true,
        }
    }

    #[test]
    fn server_urls() {
        assert_eq!(validate_server_url("http://127.0.0.1:11434"), Ok(()));
        assert_eq!(validate_server_url("http://localhost:11434/"), Ok(()));
        assert_eq!(validate_server_url("HTTPS://[::1]:8080"), Ok(()));
        assert_eq!(validate_server_url("http://127.1.2.3"), Ok(()));
        assert_eq!(validate_server_url("ftp://127.0.0.1"), Err("Use an HTTP or HTTPS URL."));
        assert_eq!(validate_server_url("http://u:p@127.0.0.1"), Err("Do not include credentials in the server URL."));
        assert_eq!(
            validate_server_url("http://192.168.1.4:11434"),
            Err("Use an Ollama server running on this computer.")
        );
        assert_eq!(validate_server_url("http://127.0.0.256"), Err("Use an Ollama server running on this computer."));
        assert_eq!(
            validate_server_url("http://127.0.0.1:11434/api"),
            Err("Enter only the server address, without a path, query, or fragment.")
        );
        assert_eq!(validate_server_url("127.0.0.1:11434"), Err("Enter a valid server URL."));
        assert_eq!(validate_server_url("http://127.0.0.1:99999"), Err("Enter a valid server URL."));
    }

    #[test]
    fn groups_models() {
        let models = [model("a", true), model("ocr", false), model("b", true), model("emb", false)];
        let groups = group_models(&models, Some("ocr"));
        let ids = |list: &[&ProviderModel]| list.iter().map(|m| m.id.clone()).collect::<Vec<_>>();
        assert_eq!(ids(&groups.shown), ["ocr", "a", "b"]);
        assert_eq!(ids(&groups.folded), ["emb"]);
        assert!(groups.selected_no_tools);
        let groups = group_models(&models, Some("a"));
        assert_eq!(ids(&groups.shown), ["a", "b"]);
        assert_eq!(groups.folded.len(), 2);
    }

    #[test]
    fn names_and_labels() {
        let mut m = model("hf.co/PaddlePaddle/PaddleOCR-VL:q4", false);
        assert_eq!(display_model_name(&m), "PaddleOCR-VL:q4");
        m.name = Some("Qwen".into());
        assert_eq!(display_model_name(&m), "Qwen");
        assert_eq!(auth_method_label("service_account"), "Service Account");
        assert_eq!(oauth_provider_name("Gemini"), "Google");
        let ollama = provider("ollama", &["local", "api_key"]);
        assert_eq!(connectable_methods(&ollama), [ConnectableAuthMethod::Local, ConnectableAuthMethod::ApiKey]);
        assert_eq!(connectable_methods(&provider("x", &["local"])), []);
    }
}
