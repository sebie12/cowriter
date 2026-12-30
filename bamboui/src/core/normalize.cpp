#include "core/normalize.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <utility>

namespace cowriter::normalize {
namespace {

bool is_ascii_space(char ch) {
    return std::isspace(static_cast<unsigned char>(ch)) != 0;
}

std::string_view trim_view(std::string_view text) {
    while (!text.empty() && is_ascii_space(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && is_ascii_space(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

std::string to_lower_ascii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

template <typename Pred>
std::string collapse_runs(std::string_view text, Pred&& matches) {
    std::string out;
    out.reserve(text.size());
    bool in_run = false;
    for (char ch : text) {
        if (matches(ch)) {
            if (!in_run) {
                out.push_back('_');
            }
            in_run = true;
        } else {
            out.push_back(ch);
            in_run = false;
        }
    }
    return out;
}

const nlohmann::json* find_field(const nlohmann::json& j, const char* key) {
    if (!j.is_object()) {
        return nullptr;
    }
    const auto it = j.find(key);
    if (it == j.end()) {
        return nullptr;
    }
    return &(*it);
}

std::optional<std::string> any_string(const nlohmann::json& j, const char* key) {
    const auto* val = find_field(j, key);
    if (!val || !val->is_string()) {
        return std::nullopt;
    }
    return val->get<std::string>();
}

std::string string_or_empty(const nlohmann::json& j, const char* key) {
    if (auto s = any_string(j, key)) {
        return *s;
    }
    return {};
}

std::optional<std::string> optional_string(const nlohmann::json& j, const char* key) {
    auto s = any_string(j, key);
    if (!s || trim_view(*s).empty()) {
        return std::nullopt;
    }
    return s;
}

std::optional<bool> optional_bool(const nlohmann::json* val) {
    if (!val || !val->is_boolean()) {
        return std::nullopt;
    }
    return val->get<bool>();
}

std::optional<std::int64_t> optional_int64(const nlohmann::json* val) {
    if (!val || val->is_null()) {
        return std::nullopt;
    }
    if (val->is_number_integer()) {
        return val->get<std::int64_t>();
    }
    if (val->is_number_unsigned()) {
        const auto u = val->get<std::uint64_t>();
        if (u <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return static_cast<std::int64_t>(u);
        }
        return std::nullopt;
    }
    if (val->is_number_float()) {
        const double d = val->get<double>();
        if (std::isfinite(d) && std::trunc(d) == d &&
            d >= static_cast<double>(std::numeric_limits<std::int64_t>::min()) &&
            d < 9223372036854775808.0) {
            return static_cast<std::int64_t>(d);
        }
    }
    return std::nullopt;
}

std::optional<std::uint64_t> token_count(const nlohmann::json* val) {
    if (!val || val->is_null()) {
        return std::nullopt;
    }
    if (val->is_number_unsigned()) {
        return val->get<std::uint64_t>();
    }
    if (val->is_number_integer()) {
        const auto n = val->get<std::int64_t>();
        if (n >= 0) {
            return static_cast<std::uint64_t>(n);
        }
        return std::nullopt;
    }
    if (val->is_number_float()) {
        const double d = val->get<double>();
        if (std::isfinite(d) && d >= 0.0 && d < 18446744073709551616.0) {
            return static_cast<std::uint64_t>(d);
        }
    }
    return std::nullopt;
}

std::string id_to_string(const nlohmann::json* val) {
    if (!val || val->is_null()) {
        return {};
    }
    if (val->is_string()) {
        return val->get<std::string>();
    }
    if (val->is_number_integer()) {
        return std::to_string(val->get<std::int64_t>());
    }
    if (val->is_number_unsigned()) {
        return std::to_string(val->get<std::uint64_t>());
    }
    if (auto n = optional_int64(val)) {
        return std::to_string(*n);
    }
    return {};
}

std::vector<std::string> string_list(const nlohmann::json* val) {
    std::vector<std::string> out;
    if (!val || !val->is_array()) {
        return out;
    }
    for (const auto& item : *val) {
        if (item.is_string()) {
            auto text = item.get<std::string>();
            if (!trim_view(text).empty()) {
                out.push_back(std::move(text));
            }
        }
    }
    return out;
}

std::map<std::string, std::uint64_t> tool_counts(const nlohmann::json* val) {
    std::map<std::string, std::uint64_t> out;
    if (!val || !val->is_object()) {
        return out;
    }
    for (auto it = val->begin(); it != val->end(); ++it) {
        if (auto count = token_count(&(*it))) {
            out.emplace(it.key(), *count);
        }
    }
    return out;
}

std::optional<ProjectSettings> normalize_project_settings(const nlohmann::json* val) {
    if (!val || !val->is_object() || val->empty()) {
        return std::nullopt;
    }
    const auto tone = any_string(*val, "tone");
    const auto writing_style = any_string(*val, "writing_style");
    const auto academic_level = any_string(*val, "academic_level");
    const auto language = any_string(*val, "language");
    const auto essay_type = any_string(*val, "essay_type");
    const auto additional = any_string(*val, "additional_instructions");

    if (!tone && !writing_style && !academic_level && !language && !essay_type && !additional) {
        return std::nullopt;
    }

    ProjectSettings settings;
    settings.tone = tone.value_or("");
    settings.writing_style = writing_style.value_or("");
    settings.academic_level = academic_level.value_or("");
    settings.language = language.value_or("");
    settings.essay_type = essay_type.value_or("");
    settings.additional_instructions = additional.value_or("");
    return settings;
}

std::map<std::string, std::string> normalize_prompt_overrides(const nlohmann::json* val) {
    std::map<std::string, std::string> out;
    if (!val || !val->is_object()) {
        return out;
    }
    for (auto it = val->begin(); it != val->end(); ++it) {
        if (it.value().is_string()) {
            out.emplace(it.key(), it.value().get<std::string>());
        }
    }
    return out;
}

std::optional<Message> normalize_project_message(const nlohmann::json& j) {
    if (!j.is_object()) {
        return std::nullopt;
    }
    const std::string id = id_to_string(find_field(j, "id"));
    if (id.empty()) {
        return std::nullopt;
    }
    const auto role_str = any_string(j, "role");
    if (!role_str) {
        return std::nullopt;
    }
    Role role = Role::User;
    if (*role_str == "user") {
        role = Role::User;
    } else if (*role_str == "assistant") {
        role = Role::Assistant;
    } else {
        return std::nullopt;
    }

    const auto content = any_string(j, "content");
    const auto created_at = any_string(j, "created_at");
    if (!content || !created_at) {
        return std::nullopt;
    }

    Message msg;
    msg.id = id;
    msg.role = role;
    msg.content = *content;
    msg.created_at = *created_at;
    msg.status = MessageStatus::Complete;
    return msg;
}

ConnectionStatus normalize_connection_status(const nlohmann::json* val) {
    if (!val || !val->is_string()) {
        return ConnectionStatus::Disconnected;
    }
    const auto& s = val->get_ref<const std::string&>();
    if (s == "connecting") return ConnectionStatus::Connecting;
    if (s == "connected") return ConnectionStatus::Connected;
    if (s == "error") return ConnectionStatus::Error;
    return ConnectionStatus::Disconnected;
}

ToolCallStatus normalize_tool_call_status(const nlohmann::json* val) {
    if (!val || !val->is_string()) {
        return ToolCallStatus::Pending;
    }
    const auto& s = val->get_ref<const std::string&>();
    if (s == "pending") return ToolCallStatus::Pending;
    if (s == "running") return ToolCallStatus::Running;
    if (s == "completed") return ToolCallStatus::Completed;
    if (s == "failed") return ToolCallStatus::Failed;
    return ToolCallStatus::Pending;
}

DocumentIndexStatus normalize_index_status(const nlohmann::json* val) {
    if (!val || !val->is_string()) {
        return DocumentIndexStatus::Pending;
    }
    const auto& s = val->get_ref<const std::string&>();
    if (s == "extracting") return DocumentIndexStatus::Extracting;
    if (s == "ready") return DocumentIndexStatus::Ready;
    if (s == "failed") return DocumentIndexStatus::Failed;
    return DocumentIndexStatus::Pending;
}

}  // namespace

std::string normalize_provider_id(std::string_view value) {
    const auto lowered = to_lower_ascii(trim_view(value));
    return collapse_runs(lowered, [](char ch) { return is_ascii_space(ch) || ch == '-'; });
}

std::string normalize_auth_method(std::string_view value) {
    const auto lowered = to_lower_ascii(trim_view(value));
    const auto normalized =
        collapse_runs(lowered, [](char ch) { return is_ascii_space(ch) || ch == '.' || ch == '-'; });
    if (normalized == "oauth" || normalized == "oauth2" || normalized == "oauth_2" ||
        normalized == "oauth_2_0") {
        return "oauth";
    }
    if (normalized == "api_key" || normalized == "apikey") {
        return "api_key";
    }
    return normalized;
}

ToolCall normalize_tool_call(const nlohmann::json& j) {
    ToolCall call;
    if (!j.is_object()) {
        return call;
    }

    const std::string raw_id = id_to_string(find_field(j, "id"));
    if (!raw_id.empty()) {
        if (raw_id.starts_with("tool-call-")) {
            call.id = raw_id;
        } else {
            call.id = "tool-call-" + raw_id;
        }
    }

    call.provider_call_id = any_string(j, "provider_call_id");
    call.tool_name = string_or_empty(j, "tool_name");

    if (const auto* in = find_field(j, "input_data")) {
        call.input = *in;
    } else if (const auto* in_alt = find_field(j, "input")) {
        call.input = *in_alt;
    } else {
        call.input = nullptr;
    }

    if (const auto* out = find_field(j, "output_data")) {
        call.output = *out;
    } else if (const auto* out_alt = find_field(j, "output")) {
        call.output = *out_alt;
    } else {
        call.output = nullptr;
    }

    call.status = normalize_tool_call_status(find_field(j, "status"));
    call.error = any_string(j, "error");

    if (auto created = any_string(j, "created_at")) {
        call.called_at = std::move(*created);
    } else {
        call.called_at = string_or_empty(j, "called_at");
    }

    if (auto completed = any_string(j, "completed_at")) {
        call.finished_at = std::move(*completed);
    } else {
        call.finished_at = any_string(j, "finished_at");
    }

    call.provider = optional_string(j, "provider");
    call.model = optional_string(j, "model");
    return call;
}

Project normalize_project(const nlohmann::json& j) {
    Project project;
    if (!j.is_object()) {
        return project;
    }

    project.id = id_to_string(find_field(j, "id"));
    if (auto name = any_string(j, "name")) {
        project.title = std::move(*name);
    } else {
        project.title = string_or_empty(j, "title");
    }
    project.path = any_string(j, "path");
    project.path_missing = optional_bool(find_field(j, "path_missing")).value_or(false);
    project.writing_context = any_string(j, "description");
    project.settings = normalize_project_settings(find_field(j, "settings"));
    project.prompt_overrides = normalize_prompt_overrides(find_field(j, "prompt_overrides"));

    if (const auto* draft = find_field(j, "draft"); draft && draft->is_object()) {
        if (any_string(*draft, "type") == "doc") {
            project.draft = *draft;
        }
    }

    project.created_at = string_or_empty(j, "created_at");
    project.updated_at = string_or_empty(j, "updated_at");

    if (const auto* conversations = find_field(j, "conversations");
        conversations && conversations->is_array()) {
        for (const auto& conv : *conversations) {
            if (!conv.is_object()) {
                continue;
            }
            std::vector<ConversationItem> items;
            if (const auto* messages = find_field(conv, "messages");
                messages && messages->is_array()) {
                for (const auto& raw_msg : *messages) {
                    if (auto msg = normalize_project_message(raw_msg)) {
                        items.emplace_back(std::move(*msg));
                    }
                }
            }
            if (const auto* calls = find_field(conv, "tool_calls");
                calls && calls->is_array()) {
                for (const auto& raw_call : *calls) {
                    if (raw_call.is_object()) {
                        items.emplace_back(normalize_tool_call(raw_call));
                    }
                }
            }
            // Stable sort keeps messages before tool calls on identical UTC ISO timestamps.
            std::stable_sort(
                items.begin(),
                items.end(),
                [](const ConversationItem& lhs, const ConversationItem& rhs) {
                    return conversation_item_time(lhs) < conversation_item_time(rhs);
                });
            project.conversation_items.insert(
                project.conversation_items.end(),
                std::make_move_iterator(items.begin()),
                std::make_move_iterator(items.end()));
        }
    }

    return project;
}

std::vector<Project> normalize_projects(const nlohmann::json& j) {
    const nlohmann::json* arr = nullptr;
    if (j.is_array()) {
        arr = &j;
    } else if (const auto* nested = find_field(j, "projects"); nested && nested->is_array()) {
        arr = nested;
    }
    std::vector<Project> out;
    if (!arr) {
        return out;
    }
    out.reserve(arr->size());
    for (const auto& item : *arr) {
        if (item.is_object()) {
            out.push_back(normalize_project(item));
        }
    }
    return out;
}

ConversationStats normalize_conversation_stats(const nlohmann::json& j) {
    ConversationStats stats;
    if (!j.is_object()) {
        return stats;
    }

    stats.total_tokens = token_count(find_field(j, "total_tokens")).value_or(0);
    stats.prompt_tokens = token_count(find_field(j, "prompt_tokens")).value_or(0);
    stats.completion_tokens = token_count(find_field(j, "completion_tokens")).value_or(0);
    stats.tools = tool_counts(find_field(j, "tools"));
    stats.untracked_replies = token_count(find_field(j, "untracked_replies")).value_or(0);

    if (const auto* models = find_field(j, "models"); models && models->is_array()) {
        stats.models.reserve(models->size());
        for (const auto& entry : *models) {
            if (!entry.is_object()) {
                continue;
            }
            ModelStats ms;
            ms.provider = optional_string(entry, "provider");
            ms.model = optional_string(entry, "model");
            ms.calls = token_count(find_field(entry, "calls")).value_or(0);
            ms.prompt_tokens = token_count(find_field(entry, "prompt_tokens")).value_or(0);
            ms.completion_tokens = token_count(find_field(entry, "completion_tokens")).value_or(0);
            ms.total_tokens = token_count(find_field(entry, "total_tokens")).value_or(0);
            ms.tools = tool_counts(find_field(entry, "tools"));
            stats.models.push_back(std::move(ms));
        }
    }

    return stats;
}

ProjectDocument normalize_document(const nlohmann::json& j) {
    ProjectDocument doc;
    if (!j.is_object()) {
        return doc;
    }

    doc.id = optional_int64(find_field(j, "id")).value_or(0);
    doc.filename = string_or_empty(j, "filename");
    doc.extension = string_or_empty(j, "extension");
    doc.content_type = string_or_empty(j, "content_type");
    doc.size_bytes = optional_int64(find_field(j, "size_bytes")).value_or(0);
    doc.created_at = string_or_empty(j, "created_at");
    doc.index_status = normalize_index_status(find_field(j, "index_status"));
    doc.index_error = any_string(j, "index_error");
    doc.extraction = any_string(j, "extraction");
    doc.pages_done = optional_int64(find_field(j, "pages_done")).value_or(0);
    doc.page_count = optional_int64(find_field(j, "page_count"));
    doc.title = optional_string(j, "title");
    doc.authors = string_list(find_field(j, "authors"));
    doc.year = optional_int64(find_field(j, "year"));
    doc.language = optional_string(j, "language");

    if (const auto src = any_string(j, "details_source")) {
        if (*src == "file") {
            doc.details_source = DetailsSource::File;
        } else if (*src == "user") {
            doc.details_source = DetailsSource::User;
        }
    }

    return doc;
}

std::vector<ProjectDocument> normalize_documents(const nlohmann::json& j) {
    const nlohmann::json* arr = nullptr;
    if (j.is_array()) {
        arr = &j;
    } else if (const auto* nested = find_field(j, "documents"); nested && nested->is_array()) {
        arr = nested;
    }
    std::vector<ProjectDocument> out;
    if (!arr) {
        return out;
    }
    out.reserve(arr->size());
    for (const auto& item : *arr) {
        if (item.is_object()) {
            out.push_back(normalize_document(item));
        }
    }
    return out;
}

Memory normalize_memory(const nlohmann::json& j) {
    Memory mem;
    if (!j.is_object()) {
        return mem;
    }

    mem.id = optional_int64(find_field(j, "id")).value_or(0);
    mem.topic = string_or_empty(j, "topic");
    mem.content = string_or_empty(j, "content");
    mem.hidden = optional_bool(find_field(j, "hidden")).value_or(false);
    mem.created_at = string_or_empty(j, "created_at");
    mem.updated_at = any_string(j, "updated_at").value_or(mem.created_at);
    return mem;
}

std::vector<Memory> normalize_memories(const nlohmann::json& j) {
    const nlohmann::json* arr = nullptr;
    if (j.is_array()) {
        arr = &j;
    } else if (const auto* nested = find_field(j, "memories"); nested && nested->is_array()) {
        arr = nested;
    }
    std::vector<Memory> out;
    if (!arr) {
        return out;
    }
    out.reserve(arr->size());
    for (const auto& item : *arr) {
        if (item.is_object()) {
            out.push_back(normalize_memory(item));
        }
    }
    return out;
}

Citation normalize_citation(const nlohmann::json& j) {
    Citation cit;
    if (!j.is_object()) {
        return cit;
    }

    cit.id = optional_int64(find_field(j, "id")).value_or(0);
    cit.document_id = optional_int64(find_field(j, "document_id")).value_or(0);
    if (const auto num = optional_int64(find_field(j, "number")); num && *num > 0) {
        cit.number = *num;
    }
    cit.claim = string_or_empty(j, "claim");
    cit.passage = optional_string(j, "passage");
    if (const auto page = optional_int64(find_field(j, "page")); page && *page > 0) {
        cit.page = *page;
    }
    cit.origin = (any_string(j, "origin") == "essay") ? CitationOrigin::Essay : CitationOrigin::Draft;
    cit.cite_key = optional_string(j, "cite_key");
    cit.bib_file = optional_string(j, "bib_file");
    cit.bib_registered = optional_bool(find_field(j, "bib_registered")).value_or(false);
    return cit;
}

std::vector<Citation> normalize_citations(const nlohmann::json& j) {
    const nlohmann::json* arr = nullptr;
    if (j.is_array()) {
        arr = &j;
    } else if (const auto* nested = find_field(j, "citations"); nested && nested->is_array()) {
        arr = nested;
    }
    std::vector<Citation> out;
    if (!arr) {
        return out;
    }
    out.reserve(arr->size());
    for (const auto& item : *arr) {
        if (item.is_object()) {
            out.push_back(normalize_citation(item));
        }
    }
    return out;
}

SupportedProvider normalize_supported_provider(const nlohmann::json& j) {
    SupportedProvider provider;
    provider.chat_supported = false;
    if (!j.is_object()) {
        return provider;
    }

    provider.id = normalize_provider_id(string_or_empty(j, "id"));
    provider.name = string_or_empty(j, "name");
    provider.description = any_string(j, "description");
    for (const auto& raw_method : string_list(find_field(j, "auth_methods"))) {
        auto method = normalize_auth_method(raw_method);
        if (std::find(provider.auth_methods.begin(), provider.auth_methods.end(), method) ==
            provider.auth_methods.end()) {
            provider.auth_methods.push_back(std::move(method));
        }
    }
    provider.chat_supported = optional_bool(find_field(j, "chat_supported")).value_or(false);
    return provider;
}

std::vector<SupportedProvider> normalize_supported_providers(const nlohmann::json& j) {
    std::vector<SupportedProvider> out;
    if (!j.is_array()) {
        return out;
    }
    out.reserve(j.size());
    for (const auto& item : j) {
        if (item.is_object()) {
            out.push_back(normalize_supported_provider(item));
        }
    }
    return out;
}

ProviderConnection normalize_connection(const nlohmann::json& j) {
    ProviderConnection conn;
    conn.status = ConnectionStatus::Disconnected;
    if (!j.is_object()) {
        return conn;
    }

    conn.id = optional_int64(find_field(j, "id")).value_or(0);
    if (auto provider = any_string(j, "provider")) {
        conn.provider_id = normalize_provider_id(*provider);
    } else if (auto provider_id = any_string(j, "provider_id")) {
        conn.provider_id = normalize_provider_id(*provider_id);
    }

    if (auto auth = any_string(j, "auth_method")) {
        conn.auth_type = normalize_auth_method(*auth);
    } else if (auto auth_type = any_string(j, "auth_type")) {
        conn.auth_type = normalize_auth_method(*auth_type);
    }

    conn.account_label = string_or_empty(j, "account_label");
    conn.endpoint_url = any_string(j, "endpoint_url");
    conn.created_at = any_string(j, "created_at");
    conn.updated_at = any_string(j, "updated_at");
    conn.status = normalize_connection_status(find_field(j, "status"));
    return conn;
}

std::vector<ProviderConnection> normalize_connections(const nlohmann::json& j) {
    std::vector<ProviderConnection> out;
    if (!j.is_array()) {
        return out;
    }
    out.reserve(j.size());
    for (const auto& item : j) {
        if (item.is_object()) {
            out.push_back(normalize_connection(item));
        }
    }
    return out;
}

ProviderModel normalize_model(const nlohmann::json& j, const std::string& fallback_provider_id) {
    ProviderModel model;
    if (!j.is_object()) {
        if (!fallback_provider_id.empty()) {
            model.provider_id = normalize_provider_id(fallback_provider_id);
        }
        return model;
    }

    model.id = string_or_empty(j, "id");
    model.name = any_string(j, "name");

    if (auto provider = optional_string(j, "provider")) {
        model.provider_id = normalize_provider_id(*provider);
    } else if (auto provider_id = optional_string(j, "provider_id")) {
        model.provider_id = normalize_provider_id(*provider_id);
    } else if (!fallback_provider_id.empty()) {
        model.provider_id = normalize_provider_id(fallback_provider_id);
    }

    if (const auto* caps = find_field(j, "capabilities"); caps && caps->is_array()) {
        std::vector<std::string> parsed_caps;
        parsed_caps.reserve(caps->size());
        for (const auto& item : *caps) {
            if (item.is_string()) {
                parsed_caps.push_back(item.get<std::string>());
            }
        }
        model.capabilities = std::move(parsed_caps);
    }

    model.parameter_size = any_string(j, "parameter_size");
    return model;
}

std::vector<ProviderModel> normalize_models(const nlohmann::json& j) {
    std::vector<ProviderModel> out;
    const nlohmann::json* arr = nullptr;
    std::string fallback_provider;

    if (j.is_object()) {
        fallback_provider = normalize_provider_id(string_or_empty(j, "provider"));
        if (const auto* models = find_field(j, "models"); models && models->is_array()) {
            arr = models;
        }
    } else if (j.is_array()) {
        arr = &j;
    }

    if (!arr) {
        return out;
    }

    out.reserve(arr->size());
    for (const auto& item : *arr) {
        if (!item.is_object()) {
            continue;
        }
        auto m = normalize_model(item, fallback_provider);
        if (!trim_view(m.id).empty()) {
            out.push_back(std::move(m));
        }
    }
    return out;
}

ConnectResult normalize_connect_result(const nlohmann::json& j) {
    ConnectResult result;
    if (!j.is_object()) {
        return result;
    }

    if (any_string(j, "status") == "connecting") {
        const auto provider = any_string(j, "provider");
        const auto attempt_id = any_string(j, "attempt_id");
        const auto auth_url = any_string(j, "authorization_url");
        if (provider && attempt_id && auth_url) {
            ProviderAuthorization auth;
            auth.provider_id = normalize_provider_id(*provider);
            auth.attempt_id = *attempt_id;
            auth.authorization_url = *auth_url;
            result.authorize = std::move(auth);
            return result;
        }
    }

    if (find_field(j, "id") != nullptr || find_field(j, "provider") != nullptr) {
        result.connected = normalize_connection(j);
    }
    return result;
}

OAuthConnectionStatus normalize_oauth_status(const nlohmann::json& j) {
    OAuthConnectionStatus status;
    if (!j.is_object()) {
        return status;
    }

    if (auto provider = any_string(j, "provider")) {
        status.provider_id = normalize_provider_id(*provider);
    } else if (auto provider_id = any_string(j, "provider_id")) {
        status.provider_id = normalize_provider_id(*provider_id);
    }

    if (auto state = any_string(j, "status")) {
        if (*state == "connecting") {
            status.status = OAuthState::Connecting;
        } else if (*state == "connected") {
            status.status = OAuthState::Connected;
        } else {
            status.status = OAuthState::Error;
        }
    }

    status.error = any_string(j, "error");
    return status;
}

std::optional<ChatStreamEvent> normalize_chat_event(const nlohmann::json& j) {
    if (!j.is_object()) {
        return std::nullopt;
    }

    const auto kind = any_string(j, "type");
    if (!kind) {
        return std::nullopt;
    }

    if (*kind == "assistant_start") {
        const auto id = any_string(j, "id");
        if (!id || id->empty()) {
            return std::nullopt;
        }
        AssistantStartEvent ev;
        ev.message_id = *id;
        ev.created_at = string_or_empty(j, "created_at");
        return ChatStreamEvent{std::move(ev)};
    }

    if (*kind == "assistant_delta") {
        const auto id = any_string(j, "id");
        const auto content = any_string(j, "content");
        if (!id || id->empty() || !content) {
            return std::nullopt;
        }
        AssistantDeltaEvent ev;
        ev.message_id = *id;
        ev.content = *content;
        return ChatStreamEvent{std::move(ev)};
    }

    if (*kind == "assistant_end") {
        const auto id = any_string(j, "id");
        if (!id || id->empty()) {
            return std::nullopt;
        }
        AssistantEndEvent ev;
        ev.message_id = *id;
        ev.finished_at = string_or_empty(j, "finished_at");
        return ChatStreamEvent{std::move(ev)};
    }

    if (*kind == "tool_call") {
        const auto* tc = find_field(j, "tool_call");
        if (!tc || !tc->is_object()) {
            return std::nullopt;
        }
        ToolCallEvent ev;
        ev.tool_call = normalize_tool_call(*tc);
        return ChatStreamEvent{std::move(ev)};
    }

    if (*kind == "usage") {
        const auto provider = any_string(j, "provider");
        const auto model = any_string(j, "model");
        if (!provider || !model) {
            return std::nullopt;
        }
        UsageEvent ev;
        ev.usage.provider = *provider;
        ev.usage.model = *model;
        ev.usage.prompt_tokens = token_count(find_field(j, "prompt_tokens"));
        ev.usage.completion_tokens = token_count(find_field(j, "completion_tokens"));
        return ChatStreamEvent{std::move(ev)};
    }

    if (*kind == "error") {
        StreamErrorEvent ev;
        ev.error = any_string(j, "error").value_or("Unknown stream error");
        return ChatStreamEvent{std::move(ev)};
    }

    if (*kind == "done") {
        return ChatStreamEvent{StreamDoneEvent{}};
    }

    return std::nullopt;
}

}  // namespace cowriter::normalize
