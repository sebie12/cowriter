#include "core/normalize.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <utility>

namespace cowriter::normalize {
namespace {

bool is_ascii_space(char character) {
    return std::isspace(static_cast<unsigned char>(character)) != 0;
}

std::string_view trim_whitespace(std::string_view text) {
    while (!text.empty() && is_ascii_space(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && is_ascii_space(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

std::string to_lower_ascii(std::string_view text) {
    std::string lowercase_text;
    lowercase_text.reserve(text.size());
    for (char character : text) {
        lowercase_text.push_back(
            static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    return lowercase_text;
}

template <typename Predicate>
std::string collapse_runs(std::string_view text, Predicate&& matches_separator) {
    std::string collapsed_text;
    collapsed_text.reserve(text.size());
    bool inside_separator_run = false;
    for (char character : text) {
        if (matches_separator(character)) {
            if (!inside_separator_run) {
                collapsed_text.push_back('_');
            }
            inside_separator_run = true;
        } else {
            collapsed_text.push_back(character);
            inside_separator_run = false;
        }
    }
    return collapsed_text;
}

const nlohmann::json* find_field(const nlohmann::json& json_object, const char* field_name) {
    if (!json_object.is_object()) {
        return nullptr;
    }
    const auto entry = json_object.find(field_name);
    if (entry == json_object.end()) {
        return nullptr;
    }
    return &(*entry);
}

std::optional<std::string> read_any_string(
    const nlohmann::json& json_object,
    const char* field_name) {
    const auto* field_value = find_field(json_object, field_name);
    if (!field_value || !field_value->is_string()) {
        return std::nullopt;
    }
    return field_value->get<std::string>();
}

std::string read_string_or_empty(const nlohmann::json& json_object, const char* field_name) {
    if (auto field_text = read_any_string(json_object, field_name)) {
        return *field_text;
    }
    return {};
}

std::optional<std::string> read_non_blank_string(
    const nlohmann::json& json_object,
    const char* field_name) {
    auto field_text = read_any_string(json_object, field_name);
    if (!field_text || trim_whitespace(*field_text).empty()) {
        return std::nullopt;
    }
    return field_text;
}

std::optional<bool> read_optional_bool(const nlohmann::json* field_value) {
    if (!field_value || !field_value->is_boolean()) {
        return std::nullopt;
    }
    return field_value->get<bool>();
}

std::optional<std::int64_t> read_optional_int64(const nlohmann::json* field_value) {
    if (!field_value || field_value->is_null()) {
        return std::nullopt;
    }
    if (field_value->is_number_integer()) {
        return field_value->get<std::int64_t>();
    }
    if (field_value->is_number_unsigned()) {
        const auto unsigned_value = field_value->get<std::uint64_t>();
        if (unsigned_value <=
            static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return static_cast<std::int64_t>(unsigned_value);
        }
        return std::nullopt;
    }
    if (field_value->is_number_float()) {
        const double floating_value = field_value->get<double>();
        if (std::isfinite(floating_value) && std::trunc(floating_value) == floating_value &&
            floating_value >=
                static_cast<double>(std::numeric_limits<std::int64_t>::min()) &&
            floating_value < 9223372036854775808.0) {
            return static_cast<std::int64_t>(floating_value);
        }
    }
    return std::nullopt;
}

std::optional<std::uint64_t> read_token_count(const nlohmann::json* field_value) {
    if (!field_value || field_value->is_null()) {
        return std::nullopt;
    }
    if (field_value->is_number_unsigned()) {
        return field_value->get<std::uint64_t>();
    }
    if (field_value->is_number_integer()) {
        const auto signed_value = field_value->get<std::int64_t>();
        if (signed_value >= 0) {
            return static_cast<std::uint64_t>(signed_value);
        }
        return std::nullopt;
    }
    if (field_value->is_number_float()) {
        const double floating_value = field_value->get<double>();
        if (std::isfinite(floating_value) && floating_value >= 0.0 &&
            floating_value < 18446744073709551616.0) {
            return static_cast<std::uint64_t>(floating_value);
        }
    }
    return std::nullopt;
}

std::string read_id_as_string(const nlohmann::json* field_value) {
    if (!field_value || field_value->is_null()) {
        return {};
    }
    if (field_value->is_string()) {
        return field_value->get<std::string>();
    }
    if (field_value->is_number_integer()) {
        return std::to_string(field_value->get<std::int64_t>());
    }
    if (field_value->is_number_unsigned()) {
        return std::to_string(field_value->get<std::uint64_t>());
    }
    if (auto parsed_integer = read_optional_int64(field_value)) {
        return std::to_string(*parsed_integer);
    }
    return {};
}

std::vector<std::string> read_non_blank_string_list(const nlohmann::json* field_value) {
    std::vector<std::string> strings;
    if (!field_value || !field_value->is_array()) {
        return strings;
    }
    for (const auto& element : *field_value) {
        if (element.is_string()) {
            auto text = element.get<std::string>();
            if (!trim_whitespace(text).empty()) {
                strings.push_back(std::move(text));
            }
        }
    }
    return strings;
}

std::map<std::string, std::uint64_t> read_tool_counts(const nlohmann::json* field_value) {
    std::map<std::string, std::uint64_t> counts;
    if (!field_value || !field_value->is_object()) {
        return counts;
    }
    for (auto entry = field_value->begin(); entry != field_value->end(); ++entry) {
        if (auto count = read_token_count(&(*entry))) {
            counts.emplace(entry.key(), *count);
        }
    }
    return counts;
}

std::optional<ProjectSettings> normalize_project_settings(const nlohmann::json* settings_json) {
    if (!settings_json || !settings_json->is_object() || settings_json->empty()) {
        return std::nullopt;
    }
    const auto tone = read_any_string(*settings_json, "tone");
    const auto writing_style = read_any_string(*settings_json, "writing_style");
    const auto academic_level = read_any_string(*settings_json, "academic_level");
    const auto language = read_any_string(*settings_json, "language");
    const auto essay_type = read_any_string(*settings_json, "essay_type");
    const auto additional_instructions =
        read_any_string(*settings_json, "additional_instructions");

    if (!tone && !writing_style && !academic_level && !language && !essay_type &&
        !additional_instructions) {
        return std::nullopt;
    }

    ProjectSettings settings;
    settings.tone = tone.value_or("");
    settings.writing_style = writing_style.value_or("");
    settings.academic_level = academic_level.value_or("");
    settings.language = language.value_or("");
    settings.essay_type = essay_type.value_or("");
    settings.additional_instructions = additional_instructions.value_or("");
    return settings;
}

std::map<std::string, std::string> normalize_prompt_overrides(const nlohmann::json* overrides_json) {
    std::map<std::string, std::string> overrides;
    if (!overrides_json || !overrides_json->is_object()) {
        return overrides;
    }
    for (auto entry = overrides_json->begin(); entry != overrides_json->end(); ++entry) {
        if (entry.value().is_string()) {
            overrides.emplace(entry.key(), entry.value().get<std::string>());
        }
    }
    return overrides;
}

std::optional<Message> normalize_project_message(const nlohmann::json& message_json) {
    if (!message_json.is_object()) {
        return std::nullopt;
    }
    const std::string message_id = read_id_as_string(find_field(message_json, "id"));
    if (message_id.empty()) {
        return std::nullopt;
    }
    const auto role_text = read_any_string(message_json, "role");
    if (!role_text) {
        return std::nullopt;
    }
    Role role = Role::User;
    if (*role_text == "user") {
        role = Role::User;
    } else if (*role_text == "assistant") {
        role = Role::Assistant;
    } else {
        return std::nullopt;
    }

    const auto content = read_any_string(message_json, "content");
    const auto created_at = read_any_string(message_json, "created_at");
    if (!content || !created_at) {
        return std::nullopt;
    }

    Message message;
    message.id = message_id;
    message.role = role;
    message.content = *content;
    message.created_at = *created_at;
    message.status = MessageStatus::Complete;
    return message;
}

ConnectionStatus normalize_connection_status(const nlohmann::json* status_json) {
    if (!status_json || !status_json->is_string()) {
        return ConnectionStatus::Disconnected;
    }
    const auto& status_text = status_json->get_ref<const std::string&>();
    if (status_text == "connecting") return ConnectionStatus::Connecting;
    if (status_text == "connected") return ConnectionStatus::Connected;
    if (status_text == "error") return ConnectionStatus::Error;
    return ConnectionStatus::Disconnected;
}

ToolCallStatus normalize_tool_call_status(const nlohmann::json* status_json) {
    if (!status_json || !status_json->is_string()) {
        return ToolCallStatus::Pending;
    }
    const auto& status_text = status_json->get_ref<const std::string&>();
    if (status_text == "pending") return ToolCallStatus::Pending;
    if (status_text == "running") return ToolCallStatus::Running;
    if (status_text == "completed") return ToolCallStatus::Completed;
    if (status_text == "failed") return ToolCallStatus::Failed;
    return ToolCallStatus::Pending;
}

DocumentIndexStatus normalize_index_status(const nlohmann::json* status_json) {
    if (!status_json || !status_json->is_string()) {
        return DocumentIndexStatus::Pending;
    }
    const auto& status_text = status_json->get_ref<const std::string&>();
    if (status_text == "extracting") return DocumentIndexStatus::Extracting;
    if (status_text == "ready") return DocumentIndexStatus::Ready;
    if (status_text == "failed") return DocumentIndexStatus::Failed;
    return DocumentIndexStatus::Pending;
}

}  // namespace

std::string normalize_provider_id(std::string_view raw_provider_id) {
    const auto lowered = to_lower_ascii(trim_whitespace(raw_provider_id));
    return collapse_runs(lowered, [](char character) {
        return is_ascii_space(character) || character == '-';
    });
}

std::string normalize_auth_method(std::string_view raw_auth_method) {
    const auto lowered = to_lower_ascii(trim_whitespace(raw_auth_method));
    const auto normalized = collapse_runs(lowered, [](char character) {
        return is_ascii_space(character) || character == '.' || character == '-';
    });
    if (normalized == "oauth" || normalized == "oauth2" || normalized == "oauth_2" ||
        normalized == "oauth_2_0") {
        return "oauth";
    }
    if (normalized == "api_key" || normalized == "apikey") {
        return "api_key";
    }
    return normalized;
}

ToolCall normalize_tool_call(const nlohmann::json& tool_call_json) {
    ToolCall tool_call;
    if (!tool_call_json.is_object()) {
        return tool_call;
    }

    const std::string raw_id = read_id_as_string(find_field(tool_call_json, "id"));
    if (!raw_id.empty()) {
        if (raw_id.starts_with("tool-call-")) {
            tool_call.id = raw_id;
        } else {
            tool_call.id = "tool-call-" + raw_id;
        }
    }

    tool_call.provider_call_id = read_any_string(tool_call_json, "provider_call_id");
    tool_call.tool_name = read_string_or_empty(tool_call_json, "tool_name");

    if (const auto* input_data_field = find_field(tool_call_json, "input_data")) {
        tool_call.input = *input_data_field;
    } else if (const auto* input_field = find_field(tool_call_json, "input")) {
        tool_call.input = *input_field;
    } else {
        tool_call.input = nullptr;
    }

    if (const auto* output_data_field = find_field(tool_call_json, "output_data")) {
        tool_call.output = *output_data_field;
    } else if (const auto* output_field = find_field(tool_call_json, "output")) {
        tool_call.output = *output_field;
    } else {
        tool_call.output = nullptr;
    }

    tool_call.status = normalize_tool_call_status(find_field(tool_call_json, "status"));
    tool_call.error = read_any_string(tool_call_json, "error");

    if (auto created_at = read_any_string(tool_call_json, "created_at")) {
        tool_call.called_at = std::move(*created_at);
    } else {
        tool_call.called_at = read_string_or_empty(tool_call_json, "called_at");
    }

    if (auto completed_at = read_any_string(tool_call_json, "completed_at")) {
        tool_call.finished_at = std::move(*completed_at);
    } else {
        tool_call.finished_at = read_any_string(tool_call_json, "finished_at");
    }

    tool_call.provider = read_non_blank_string(tool_call_json, "provider");
    tool_call.model = read_non_blank_string(tool_call_json, "model");
    return tool_call;
}

Project normalize_project(const nlohmann::json& project_json) {
    Project project;
    if (!project_json.is_object()) {
        return project;
    }

    project.id = read_id_as_string(find_field(project_json, "id"));
    if (auto name = read_any_string(project_json, "name")) {
        project.title = std::move(*name);
    } else {
        project.title = read_string_or_empty(project_json, "title");
    }
    project.path = read_any_string(project_json, "path");
    project.path_missing = read_optional_bool(find_field(project_json, "path_missing")).value_or(false);
    project.writing_context = read_any_string(project_json, "description");
    project.settings = normalize_project_settings(find_field(project_json, "settings"));
    project.prompt_overrides = normalize_prompt_overrides(find_field(project_json, "prompt_overrides"));

    if (const auto* draft_json = find_field(project_json, "draft");
        draft_json && draft_json->is_object()) {
        if (read_any_string(*draft_json, "type") == "doc") {
            project.draft.emplace(*draft_json);
        }
    }

    project.created_at = read_string_or_empty(project_json, "created_at");
    project.updated_at = read_string_or_empty(project_json, "updated_at");

    if (const auto* conversations = find_field(project_json, "conversations");
        conversations && conversations->is_array()) {
        for (const auto& conversation : *conversations) {
            if (!conversation.is_object()) {
                continue;
            }
            std::vector<ConversationItem> merged_items;
            if (const auto* messages = find_field(conversation, "messages");
                messages && messages->is_array()) {
                for (const auto& raw_message : *messages) {
                    if (auto message = normalize_project_message(raw_message)) {
                        merged_items.emplace_back(std::move(*message));
                    }
                }
            }
            if (const auto* tool_calls = find_field(conversation, "tool_calls");
                tool_calls && tool_calls->is_array()) {
                for (const auto& raw_tool_call : *tool_calls) {
                    if (raw_tool_call.is_object()) {
                        merged_items.emplace_back(normalize_tool_call(raw_tool_call));
                    }
                }
            }
            // Stable sort keeps messages before tool calls on identical UTC ISO timestamps.
            std::stable_sort(
                merged_items.begin(),
                merged_items.end(),
                [](const ConversationItem& left_item, const ConversationItem& right_item) {
                    return conversation_item_time(left_item) < conversation_item_time(right_item);
                });
            project.conversation_items.insert(
                project.conversation_items.end(),
                std::make_move_iterator(merged_items.begin()),
                std::make_move_iterator(merged_items.end()));
        }
    }

    return project;
}

std::vector<Project> normalize_projects(const nlohmann::json& projects_json) {
    const nlohmann::json* json_array = nullptr;
    if (projects_json.is_array()) {
        json_array = &projects_json;
    } else if (const auto* nested = find_field(projects_json, "projects");
               nested && nested->is_array()) {
        json_array = nested;
    }
    std::vector<Project> projects;
    if (!json_array) {
        return projects;
    }
    projects.reserve(json_array->size());
    for (const auto& project_json : *json_array) {
        if (project_json.is_object()) {
            projects.push_back(normalize_project(project_json));
        }
    }
    return projects;
}

ConversationStats normalize_conversation_stats(const nlohmann::json& stats_json) {
    ConversationStats stats;
    if (!stats_json.is_object()) {
        return stats;
    }

    stats.total_tokens = read_token_count(find_field(stats_json, "total_tokens")).value_or(0);
    stats.prompt_tokens = read_token_count(find_field(stats_json, "prompt_tokens")).value_or(0);
    stats.completion_tokens =
        read_token_count(find_field(stats_json, "completion_tokens")).value_or(0);
    stats.tools = read_tool_counts(find_field(stats_json, "tools"));
    stats.untracked_replies =
        read_token_count(find_field(stats_json, "untracked_replies")).value_or(0);

    if (const auto* models = find_field(stats_json, "models"); models && models->is_array()) {
        stats.models.reserve(models->size());
        for (const auto& model_entry : *models) {
            if (!model_entry.is_object()) {
                continue;
            }
            ModelStats model_stats;
            model_stats.provider = read_non_blank_string(model_entry, "provider");
            model_stats.model = read_non_blank_string(model_entry, "model");
            model_stats.calls = read_token_count(find_field(model_entry, "calls")).value_or(0);
            model_stats.prompt_tokens =
                read_token_count(find_field(model_entry, "prompt_tokens")).value_or(0);
            model_stats.completion_tokens =
                read_token_count(find_field(model_entry, "completion_tokens")).value_or(0);
            model_stats.total_tokens =
                read_token_count(find_field(model_entry, "total_tokens")).value_or(0);
            model_stats.tools = read_tool_counts(find_field(model_entry, "tools"));
            stats.models.push_back(std::move(model_stats));
        }
    }

    return stats;
}

ProjectDocument normalize_document(const nlohmann::json& document_json) {
    ProjectDocument document;
    if (!document_json.is_object()) {
        return document;
    }

    document.id = read_optional_int64(find_field(document_json, "id")).value_or(0);
    document.filename = read_string_or_empty(document_json, "filename");
    document.extension = read_string_or_empty(document_json, "extension");
    document.content_type = read_string_or_empty(document_json, "content_type");
    document.size_bytes = read_optional_int64(find_field(document_json, "size_bytes")).value_or(0);
    document.created_at = read_string_or_empty(document_json, "created_at");
    document.index_status = normalize_index_status(find_field(document_json, "index_status"));
    document.index_error = read_any_string(document_json, "index_error");
    document.extraction = read_any_string(document_json, "extraction");
    document.pages_done = read_optional_int64(find_field(document_json, "pages_done")).value_or(0);
    document.page_count = read_optional_int64(find_field(document_json, "page_count"));
    document.title = read_non_blank_string(document_json, "title");
    document.authors = read_non_blank_string_list(find_field(document_json, "authors"));
    document.year = read_optional_int64(find_field(document_json, "year"));
    document.language = read_non_blank_string(document_json, "language");

    if (const auto details_source_text = read_any_string(document_json, "details_source")) {
        if (*details_source_text == "file") {
            document.details_source = DetailsSource::File;
        } else if (*details_source_text == "user") {
            document.details_source = DetailsSource::User;
        }
    }

    return document;
}

std::vector<ProjectDocument> normalize_documents(const nlohmann::json& documents_json) {
    const nlohmann::json* json_array = nullptr;
    if (documents_json.is_array()) {
        json_array = &documents_json;
    } else if (const auto* nested = find_field(documents_json, "documents");
               nested && nested->is_array()) {
        json_array = nested;
    }
    std::vector<ProjectDocument> documents;
    if (!json_array) {
        return documents;
    }
    documents.reserve(json_array->size());
    for (const auto& document_json : *json_array) {
        if (document_json.is_object()) {
            documents.push_back(normalize_document(document_json));
        }
    }
    return documents;
}

Memory normalize_memory(const nlohmann::json& memory_json) {
    Memory memory;
    if (!memory_json.is_object()) {
        return memory;
    }

    memory.id = read_optional_int64(find_field(memory_json, "id")).value_or(0);
    memory.topic = read_string_or_empty(memory_json, "topic");
    memory.content = read_string_or_empty(memory_json, "content");
    memory.hidden = read_optional_bool(find_field(memory_json, "hidden")).value_or(false);
    memory.created_at = read_string_or_empty(memory_json, "created_at");
    memory.updated_at = read_any_string(memory_json, "updated_at").value_or(memory.created_at);
    return memory;
}

std::vector<Memory> normalize_memories(const nlohmann::json& memories_json) {
    const nlohmann::json* json_array = nullptr;
    if (memories_json.is_array()) {
        json_array = &memories_json;
    } else if (const auto* nested = find_field(memories_json, "memories");
               nested && nested->is_array()) {
        json_array = nested;
    }
    std::vector<Memory> memories;
    if (!json_array) {
        return memories;
    }
    memories.reserve(json_array->size());
    for (const auto& memory_json : *json_array) {
        if (memory_json.is_object()) {
            memories.push_back(normalize_memory(memory_json));
        }
    }
    return memories;
}

Citation normalize_citation(const nlohmann::json& citation_json) {
    Citation citation;
    if (!citation_json.is_object()) {
        return citation;
    }

    citation.id = read_optional_int64(find_field(citation_json, "id")).value_or(0);
    citation.document_id = read_optional_int64(find_field(citation_json, "document_id")).value_or(0);
    if (const auto citation_number = read_optional_int64(find_field(citation_json, "number"));
        citation_number && *citation_number > 0) {
        citation.number = *citation_number;
    }
    citation.claim = read_string_or_empty(citation_json, "claim");
    citation.passage = read_non_blank_string(citation_json, "passage");
    if (const auto page_number = read_optional_int64(find_field(citation_json, "page"));
        page_number && *page_number > 0) {
        citation.page = *page_number;
    }
    citation.origin = (read_any_string(citation_json, "origin") == "essay") ? CitationOrigin::Essay
                                                                            : CitationOrigin::Draft;
    citation.cite_key = read_non_blank_string(citation_json, "cite_key");
    citation.bib_file = read_non_blank_string(citation_json, "bib_file");
    citation.bib_registered =
        read_optional_bool(find_field(citation_json, "bib_registered")).value_or(false);
    return citation;
}

std::vector<Citation> normalize_citations(const nlohmann::json& citations_json) {
    const nlohmann::json* json_array = nullptr;
    if (citations_json.is_array()) {
        json_array = &citations_json;
    } else if (const auto* nested = find_field(citations_json, "citations");
               nested && nested->is_array()) {
        json_array = nested;
    }
    std::vector<Citation> citations;
    if (!json_array) {
        return citations;
    }
    citations.reserve(json_array->size());
    for (const auto& citation_json : *json_array) {
        if (citation_json.is_object()) {
            citations.push_back(normalize_citation(citation_json));
        }
    }
    return citations;
}

SupportedProvider normalize_supported_provider(const nlohmann::json& provider_json) {
    SupportedProvider provider;
    provider.chat_supported = false;
    if (!provider_json.is_object()) {
        return provider;
    }

    provider.id = normalize_provider_id(read_string_or_empty(provider_json, "id"));
    provider.name = read_string_or_empty(provider_json, "name");
    provider.description = read_any_string(provider_json, "description");
    for (const auto& raw_method : read_non_blank_string_list(find_field(provider_json, "auth_methods"))) {
        auto normalized_method = normalize_auth_method(raw_method);
        if (std::find(provider.auth_methods.begin(), provider.auth_methods.end(), normalized_method) ==
            provider.auth_methods.end()) {
            provider.auth_methods.push_back(std::move(normalized_method));
        }
    }
    provider.chat_supported =
        read_optional_bool(find_field(provider_json, "chat_supported")).value_or(false);
    return provider;
}

std::vector<SupportedProvider> normalize_supported_providers(const nlohmann::json& providers_json) {
    std::vector<SupportedProvider> providers;
    if (!providers_json.is_array()) {
        return providers;
    }
    providers.reserve(providers_json.size());
    for (const auto& provider_json : providers_json) {
        if (provider_json.is_object()) {
            providers.push_back(normalize_supported_provider(provider_json));
        }
    }
    return providers;
}

ProviderConnection normalize_connection(const nlohmann::json& connection_json) {
    ProviderConnection connection;
    connection.status = ConnectionStatus::Disconnected;
    if (!connection_json.is_object()) {
        return connection;
    }

    connection.id = read_optional_int64(find_field(connection_json, "id")).value_or(0);
    if (auto provider = read_any_string(connection_json, "provider")) {
        connection.provider_id = normalize_provider_id(*provider);
    } else if (auto provider_id = read_any_string(connection_json, "provider_id")) {
        connection.provider_id = normalize_provider_id(*provider_id);
    }

    if (auto auth_method_text = read_any_string(connection_json, "auth_method")) {
        connection.auth_type = normalize_auth_method(*auth_method_text);
    } else if (auto auth_type_text = read_any_string(connection_json, "auth_type")) {
        connection.auth_type = normalize_auth_method(*auth_type_text);
    }

    connection.account_label = read_string_or_empty(connection_json, "account_label");
    connection.endpoint_url = read_any_string(connection_json, "endpoint_url");
    connection.created_at = read_any_string(connection_json, "created_at");
    connection.updated_at = read_any_string(connection_json, "updated_at");
    connection.status = normalize_connection_status(find_field(connection_json, "status"));
    return connection;
}

std::vector<ProviderConnection> normalize_connections(const nlohmann::json& connections_json) {
    std::vector<ProviderConnection> connections;
    if (!connections_json.is_array()) {
        return connections;
    }
    connections.reserve(connections_json.size());
    for (const auto& connection_json : connections_json) {
        if (connection_json.is_object()) {
            connections.push_back(normalize_connection(connection_json));
        }
    }
    return connections;
}

ProviderModel normalize_model(
    const nlohmann::json& model_json,
    const std::string& fallback_provider_id) {
    ProviderModel model;
    if (!model_json.is_object()) {
        if (!fallback_provider_id.empty()) {
            model.provider_id = normalize_provider_id(fallback_provider_id);
        }
        return model;
    }

    model.id = read_string_or_empty(model_json, "id");
    model.name = read_any_string(model_json, "name");

    if (auto provider = read_non_blank_string(model_json, "provider")) {
        model.provider_id = normalize_provider_id(*provider);
    } else if (auto provider_id = read_non_blank_string(model_json, "provider_id")) {
        model.provider_id = normalize_provider_id(*provider_id);
    } else if (!fallback_provider_id.empty()) {
        model.provider_id = normalize_provider_id(fallback_provider_id);
    }

    if (const auto* capabilities_json = find_field(model_json, "capabilities");
        capabilities_json && capabilities_json->is_array()) {
        std::vector<std::string> parsed_capabilities;
        parsed_capabilities.reserve(capabilities_json->size());
        for (const auto& capability_entry : *capabilities_json) {
            if (capability_entry.is_string()) {
                parsed_capabilities.push_back(capability_entry.get<std::string>());
            }
        }
        model.capabilities = std::move(parsed_capabilities);
    }

    model.parameter_size = read_any_string(model_json, "parameter_size");
    return model;
}

std::vector<ProviderModel> normalize_models(const nlohmann::json& models_json) {
    std::vector<ProviderModel> models;
    const nlohmann::json* json_array = nullptr;
    std::string fallback_provider;

    if (models_json.is_object()) {
        fallback_provider = normalize_provider_id(read_string_or_empty(models_json, "provider"));
        if (const auto* nested_models = find_field(models_json, "models");
            nested_models && nested_models->is_array()) {
            json_array = nested_models;
        }
    } else if (models_json.is_array()) {
        json_array = &models_json;
    }

    if (!json_array) {
        return models;
    }

    models.reserve(json_array->size());
    for (const auto& model_json : *json_array) {
        if (!model_json.is_object()) {
            continue;
        }
        auto normalized_model = normalize_model(model_json, fallback_provider);
        if (!trim_whitespace(normalized_model.id).empty()) {
            models.push_back(std::move(normalized_model));
        }
    }
    return models;
}

ConnectResult normalize_connect_result(const nlohmann::json& connect_result_json) {
    ConnectResult result;
    if (!connect_result_json.is_object()) {
        return result;
    }

    if (read_any_string(connect_result_json, "status") == "connecting") {
        const auto provider = read_any_string(connect_result_json, "provider");
        const auto attempt_id = read_any_string(connect_result_json, "attempt_id");
        const auto authorization_url = read_any_string(connect_result_json, "authorization_url");
        if (provider && attempt_id && authorization_url) {
            ProviderAuthorization authorization;
            authorization.provider_id = normalize_provider_id(*provider);
            authorization.attempt_id = *attempt_id;
            authorization.authorization_url = *authorization_url;
            result.authorize = std::move(authorization);
            return result;
        }
    }

    if (find_field(connect_result_json, "id") != nullptr ||
        find_field(connect_result_json, "provider") != nullptr) {
        result.connected = normalize_connection(connect_result_json);
    }
    return result;
}

OAuthConnectionStatus normalize_oauth_status(const nlohmann::json& oauth_status_json) {
    OAuthConnectionStatus status;
    if (!oauth_status_json.is_object()) {
        return status;
    }

    if (auto provider = read_any_string(oauth_status_json, "provider")) {
        status.provider_id = normalize_provider_id(*provider);
    } else if (auto provider_id = read_any_string(oauth_status_json, "provider_id")) {
        status.provider_id = normalize_provider_id(*provider_id);
    }

    if (auto state_text = read_any_string(oauth_status_json, "status")) {
        if (*state_text == "connecting") {
            status.status = OAuthState::Connecting;
        } else if (*state_text == "connected") {
            status.status = OAuthState::Connected;
        } else {
            status.status = OAuthState::Error;
        }
    }

    status.error = read_any_string(oauth_status_json, "error");
    return status;
}

std::optional<ChatStreamEvent> normalize_chat_event(const nlohmann::json& event_json) {
    if (!event_json.is_object()) {
        return std::nullopt;
    }

    const auto event_type = read_any_string(event_json, "type");
    if (!event_type) {
        return std::nullopt;
    }

    if (*event_type == "assistant_start") {
        const auto message_id = read_any_string(event_json, "id");
        if (!message_id || message_id->empty()) {
            return std::nullopt;
        }
        AssistantStartEvent start_event;
        start_event.message_id = *message_id;
        start_event.created_at = read_string_or_empty(event_json, "created_at");
        return ChatStreamEvent{std::move(start_event)};
    }

    if (*event_type == "assistant_delta") {
        const auto message_id = read_any_string(event_json, "id");
        const auto content = read_any_string(event_json, "content");
        if (!message_id || message_id->empty() || !content) {
            return std::nullopt;
        }
        AssistantDeltaEvent delta_event;
        delta_event.message_id = *message_id;
        delta_event.content = *content;
        return ChatStreamEvent{std::move(delta_event)};
    }

    if (*event_type == "assistant_end") {
        const auto message_id = read_any_string(event_json, "id");
        if (!message_id || message_id->empty()) {
            return std::nullopt;
        }
        AssistantEndEvent end_event;
        end_event.message_id = *message_id;
        end_event.finished_at = read_string_or_empty(event_json, "finished_at");
        return ChatStreamEvent{std::move(end_event)};
    }

    if (*event_type == "tool_call") {
        const auto* tool_call_json = find_field(event_json, "tool_call");
        if (!tool_call_json || !tool_call_json->is_object()) {
            return std::nullopt;
        }
        ToolCallEvent tool_call_event;
        tool_call_event.tool_call = normalize_tool_call(*tool_call_json);
        return ChatStreamEvent{std::move(tool_call_event)};
    }

    if (*event_type == "usage") {
        const auto provider = read_any_string(event_json, "provider");
        const auto model = read_any_string(event_json, "model");
        if (!provider || !model) {
            return std::nullopt;
        }
        UsageEvent usage_event;
        usage_event.usage.provider = *provider;
        usage_event.usage.model = *model;
        usage_event.usage.prompt_tokens = read_token_count(find_field(event_json, "prompt_tokens"));
        usage_event.usage.completion_tokens =
            read_token_count(find_field(event_json, "completion_tokens"));
        return ChatStreamEvent{std::move(usage_event)};
    }

    if (*event_type == "error") {
        StreamErrorEvent error_event;
        error_event.error = read_any_string(event_json, "error").value_or("Unknown stream error");
        return ChatStreamEvent{std::move(error_event)};
    }

    if (*event_type == "done") {
        return ChatStreamEvent{StreamDoneEvent{}};
    }

    return std::nullopt;
}

}  // namespace cowriter::normalize
