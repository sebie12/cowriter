#include "controllers/provider_controller.hpp"

#include <string_view>
#include <utility>

#include "core/providers.hpp"

namespace cowriter {

namespace {

std::string trim_whitespace(std::string_view text) {
    std::size_t start_offset = 0;
    while (start_offset < text.size() &&
           (text[start_offset] == ' ' || text[start_offset] == '\t' ||
            text[start_offset] == '\n' || text[start_offset] == '\r')) {
        ++start_offset;
    }
    std::size_t end_offset = text.size();
    while (end_offset > start_offset &&
           (text[end_offset - 1] == ' ' || text[end_offset - 1] == '\t' ||
            text[end_offset - 1] == '\n' || text[end_offset - 1] == '\r')) {
        --end_offset;
    }
    return std::string(text.substr(start_offset, end_offset - start_offset));
}

}  // namespace

ProviderController::ProviderController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {}

ProviderController::~ProviderController() {
    std::lock_guard<std::mutex> worker_lock(worker_lifecycle_mutex_);
    if (operation_worker_.joinable()) {
        operation_worker_.join();
    }
}

std::optional<std::string> ProviderController::pick_default_model_id(
    const std::map<std::int64_t, std::vector<ProviderModel>>& models_by_connection,
    std::int64_t connection_id) {
    const auto models_entry = models_by_connection.find(connection_id);
    if (models_entry == models_by_connection.end() || models_entry->second.empty()) {
        return std::nullopt;
    }
    const auto chat_models = providers::filter_chat_models(models_entry->second);
    if (!chat_models.empty()) {
        return chat_models.front().id;
    }
    return models_entry->second.front().id;
}

void ProviderController::resolve_selected_model(
    const std::vector<ProviderConnection>& connections,
    const std::map<std::int64_t, std::vector<ProviderModel>>& models_by_connection,
    const std::optional<std::int64_t>& preferred_connection_id,
    std::optional<std::int64_t>& selected_connection_id,
    std::optional<std::string>& selected_model_id) {
    if (preferred_connection_id.has_value()) {
        selected_connection_id = preferred_connection_id;
        selected_model_id =
            pick_default_model_id(models_by_connection, *preferred_connection_id);
        return;
    }

    bool selected_still_exists = false;
    if (selected_connection_id.has_value()) {
        for (const auto& connection : connections) {
            if (connection.id == *selected_connection_id) {
                selected_still_exists = true;
                break;
            }
        }
    }

    if (!selected_still_exists) {
        if (!connections.empty()) {
            selected_connection_id = connections.front().id;
            selected_model_id =
                pick_default_model_id(models_by_connection, connections.front().id);
        } else {
            selected_connection_id = std::nullopt;
            selected_model_id = std::nullopt;
        }
        return;
    }

    if (selected_connection_id.has_value() && !selected_model_id.has_value()) {
        selected_model_id = pick_default_model_id(models_by_connection, *selected_connection_id);
    }
}

ProviderSnapshot ProviderController::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ProviderSnapshot{
        .supported_providers = supported_providers_,
        .connections = connections_,
        .models_by_connection = models_by_connection_,
        .busy = busy_,
        .has_loaded = has_loaded_,
        .status_message = status_message_,
        .error_message = error_message_,
    };
}

void ProviderController::clear_status_message() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        status_message_ = std::nullopt;
    }
    bump_revision();
}

void ProviderController::clear_error_message() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = std::nullopt;
    }
    bump_revision();
}

bool ProviderController::has_loaded() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return has_loaded_;
}

bool ProviderController::has_inflight_work() const {
    return inflight_operations_.load(std::memory_order_acquire) > 0;
}

std::uint64_t ProviderController::revision() const {
    return revision_.load(std::memory_order_acquire);
}

void ProviderController::bump_revision() {
    revision_.fetch_add(1, std::memory_order_acq_rel);
}

ProviderController::FetchedConnectionsData ProviderController::fetch_connections_and_models() const {
    FetchedConnectionsData fetched;
    const auto connections_result = api_client_->list_connections();
    if (!connections_result.ok()) {
        fetched.succeeded = false;
        fetched.error_message = connections_result.error.has_value()
                                    ? connections_result.error->message
                                    : "Failed to load provider connections.";
        return fetched;
    }

    fetched.succeeded = true;
    fetched.connections = *connections_result.value;
    for (const auto& connection : fetched.connections) {
        const auto models_result = api_client_->list_models(connection.id);
        if (models_result.ok()) {
            fetched.models_by_connection[connection.id] = *models_result.value;
        }
    }
    return fetched;
}

bool ProviderController::refresh_all_impl(bool already_marked_busy) {
    if (!api_client_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (already_marked_busy) {
                busy_ = false;
            }
            error_message_ = "API client is not configured.";
            status_message_ = std::nullopt;
        }
        if (already_marked_busy) {
            inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        }
        bump_revision();
        return false;
    }

    if (!already_marked_busy) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_) {
            return false;
        }
        busy_ = true;
        error_message_ = std::nullopt;
        status_message_ = std::nullopt;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    const auto supported_providers_result = api_client_->list_supported_providers();
    FetchedConnectionsData fetched_connections = fetch_connections_and_models();

    bool succeeded = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (supported_providers_result.ok()) {
            supported_providers_ = *supported_providers_result.value;
        }
        if (fetched_connections.succeeded) {
            connections_ = std::move(fetched_connections.connections);
            models_by_connection_ = std::move(fetched_connections.models_by_connection);
            has_loaded_ = true;
            status_message_ = "Provider connections refreshed.";
            error_message_ = std::nullopt;
            succeeded = true;
        } else {
            error_message_ = fetched_connections.error_message.has_value()
                                 ? fetched_connections.error_message
                                 : std::optional<std::string>("Failed to refresh providers.");
            status_message_ = std::nullopt;
            succeeded = false;
        }
        busy_ = false;
    }

    inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
    bump_revision();
    return succeeded;
}

bool ProviderController::refresh_all() {
    return refresh_all_impl(false);
}

ApiResult<ConnectResult> ProviderController::connect_api_key_impl(
    const std::string& provider_id,
    const std::string& trimmed_api_key,
    bool already_marked_busy) {
    const std::string display_name = providers::provider_display_name(provider_id);

    if (!api_client_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (already_marked_busy) {
                busy_ = false;
            }
            error_message_ = "API client is not configured.";
            status_message_ = std::nullopt;
        }
        if (already_marked_busy) {
            inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        }
        bump_revision();
        return ApiResult<ConnectResult>::failure(0, "API client is not configured.");
    }

    if (trimmed_api_key.empty()) {
        const std::string validation_error = "Enter an API key for " + display_name + " first.";
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (already_marked_busy) {
                busy_ = false;
            }
            error_message_ = validation_error;
            status_message_ = std::nullopt;
        }
        if (already_marked_busy) {
            inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        }
        bump_revision();
        return ApiResult<ConnectResult>::failure(400, validation_error);
    }

    if (!already_marked_busy) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_) {
            return ApiResult<ConnectResult>::failure(
                409, "Another provider operation is in progress.");
        }
        busy_ = true;
        error_message_ = std::nullopt;
        status_message_ = std::nullopt;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    ConnectProviderInput connect_input;
    connect_input.provider_id = provider_id;
    connect_input.auth_method = ConnectableAuthMethod::ApiKey;
    connect_input.api_key = trimmed_api_key;

    const ApiResult<ConnectResult> connect_result = api_client_->connect_provider(connect_input);
    if (!connect_result.ok()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            busy_ = false;
            error_message_ = connect_result.error.has_value()
                                 ? connect_result.error->message
                                 : ("Failed to connect " + display_name + ".");
            status_message_ = std::nullopt;
        }
        inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        bump_revision();
        return connect_result;
    }

    FetchedConnectionsData fetched_connections = fetch_connections_and_models();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (fetched_connections.succeeded) {
            connections_ = std::move(fetched_connections.connections);
            models_by_connection_ = std::move(fetched_connections.models_by_connection);
            has_loaded_ = true;
        }
        busy_ = false;
        status_message_ = display_name + " connected.";
        error_message_ = std::nullopt;
    }

    inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
    bump_revision();
    return connect_result;
}

ApiResult<ConnectResult> ProviderController::connect_api_key(
    const std::string& provider_id, const std::string& api_key) {
    return connect_api_key_impl(provider_id, trim_whitespace(api_key), false);
}

ApiResult<ConnectResult> ProviderController::connect_ollama_impl(
    const std::string& normalized_server_url, bool already_marked_busy) {
    if (!api_client_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (already_marked_busy) {
                busy_ = false;
            }
            error_message_ = "API client is not configured.";
            status_message_ = std::nullopt;
        }
        if (already_marked_busy) {
            inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        }
        bump_revision();
        return ApiResult<ConnectResult>::failure(0, "API client is not configured.");
    }

    if (!already_marked_busy) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_) {
            return ApiResult<ConnectResult>::failure(
                409, "Another provider operation is in progress.");
        }
        busy_ = true;
        error_message_ = std::nullopt;
        status_message_ = std::nullopt;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    ConnectProviderInput connect_input;
    connect_input.provider_id = "ollama";
    connect_input.auth_method = ConnectableAuthMethod::Local;
    connect_input.server_url = normalized_server_url;

    const ApiResult<ConnectResult> connect_result = api_client_->connect_provider(connect_input);
    if (!connect_result.ok()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            busy_ = false;
            error_message_ = connect_result.error.has_value()
                                 ? connect_result.error->message
                                 : "Failed to connect Ollama.";
            status_message_ = std::nullopt;
        }
        inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        bump_revision();
        return connect_result;
    }

    FetchedConnectionsData fetched_connections = fetch_connections_and_models();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (fetched_connections.succeeded) {
            connections_ = std::move(fetched_connections.connections);
            models_by_connection_ = std::move(fetched_connections.models_by_connection);
            has_loaded_ = true;
        }
        busy_ = false;
        status_message_ = "Ollama connected at " + normalized_server_url + ".";
        error_message_ = std::nullopt;
    }

    inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
    bump_revision();
    return connect_result;
}

ApiResult<ConnectResult> ProviderController::connect_ollama(const std::string& raw_server_url) {
    const std::string trimmed_url = trim_whitespace(raw_server_url);
    if (trimmed_url.empty()) {
        const std::string missing_url_message =
            "Enter an Ollama server URL (e.g. http://127.0.0.1:11434).";
        {
            std::lock_guard<std::mutex> lock(mutex_);
            error_message_ = missing_url_message;
            status_message_ = std::nullopt;
        }
        bump_revision();
        return ApiResult<ConnectResult>::failure(400, missing_url_message);
    }

    if (const auto validation_error = providers::validate_ollama_url(trimmed_url);
        validation_error.has_value()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            error_message_ = *validation_error;
            status_message_ = std::nullopt;
        }
        bump_revision();
        return ApiResult<ConnectResult>::failure(400, *validation_error);
    }

    const std::string normalized_url = providers::normalize_ollama_url(trimmed_url);
    return connect_ollama_impl(normalized_url, false);
}

bool ProviderController::disconnect_impl(std::int64_t connection_id, bool already_marked_busy) {
    if (!api_client_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (already_marked_busy) {
                busy_ = false;
            }
            error_message_ = "API client is not configured.";
            status_message_ = std::nullopt;
        }
        if (already_marked_busy) {
            inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        }
        bump_revision();
        return false;
    }

    std::string display_name = "Provider";
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!already_marked_busy) {
            if (busy_) {
                return false;
            }
            busy_ = true;
            error_message_ = std::nullopt;
            status_message_ = std::nullopt;
            inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
        }
        for (const auto& connection : connections_) {
            if (connection.id == connection_id) {
                display_name = providers::provider_display_name(connection.provider_id);
                break;
            }
        }
    }
    bump_revision();

    const EmptyResult disconnect_result = api_client_->disconnect_provider(connection_id);
    if (!disconnect_result.ok()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            busy_ = false;
            error_message_ = disconnect_result.error.has_value()
                                 ? disconnect_result.error->message
                                 : ("Failed to disconnect " + display_name + ".");
            status_message_ = std::nullopt;
        }
        inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        bump_revision();
        return false;
    }

    FetchedConnectionsData fetched_connections = fetch_connections_and_models();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (fetched_connections.succeeded) {
            connections_ = std::move(fetched_connections.connections);
            models_by_connection_ = std::move(fetched_connections.models_by_connection);
            has_loaded_ = true;
        }
        busy_ = false;
        status_message_ = display_name + " disconnected.";
        error_message_ = std::nullopt;
    }

    inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
    bump_revision();
    return true;
}

bool ProviderController::disconnect(std::int64_t connection_id) {
    return disconnect_impl(connection_id, false);
}

bool ProviderController::ensure_loaded_async(RefreshCompleteCallback on_complete) {
    if (!api_client_) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (initial_load_started_ || has_loaded_ || busy_) {
            return false;
        }
        initial_load_started_ = true;
        busy_ = true;
        error_message_ = std::nullopt;
        status_message_ = std::nullopt;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    std::lock_guard<std::mutex> worker_lock(worker_lifecycle_mutex_);
    if (operation_worker_.joinable()) {
        operation_worker_.join();
    }

    operation_worker_ = std::thread(
        [this, complete_callback = std::move(on_complete)]() {
            const bool succeeded = refresh_all_impl(true);
            if (succeeded) {
                std::lock_guard<std::mutex> lock(mutex_);
                // Silent auto-load on first entry should not display a manual refresh banner.
                status_message_ = std::nullopt;
            }
            bump_revision();
            if (complete_callback) {
                complete_callback(succeeded, snapshot());
            }
        });
    return true;
}

bool ProviderController::refresh_all_async(RefreshCompleteCallback on_complete) {
    if (!api_client_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            error_message_ = "API client is not configured.";
            status_message_ = std::nullopt;
        }
        bump_revision();
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_) {
            return false;
        }
        initial_load_started_ = true;
        busy_ = true;
        error_message_ = std::nullopt;
        status_message_ = std::nullopt;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    std::lock_guard<std::mutex> worker_lock(worker_lifecycle_mutex_);
    if (operation_worker_.joinable()) {
        operation_worker_.join();
    }

    operation_worker_ = std::thread(
        [this, complete_callback = std::move(on_complete)]() {
            const bool succeeded = refresh_all_impl(true);
            if (complete_callback) {
                complete_callback(succeeded, snapshot());
            }
        });
    return true;
}

bool ProviderController::connect_api_key_async(
    std::string provider_id,
    std::string api_key,
    ConnectCompleteCallback on_complete) {
    const std::string display_name = providers::provider_display_name(provider_id);
    const std::string trimmed_api_key = trim_whitespace(api_key);

    if (trimmed_api_key.empty()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            error_message_ = "Enter an API key for " + display_name + " first.";
            status_message_ = std::nullopt;
        }
        bump_revision();
        return false;
    }

    if (!api_client_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            error_message_ = "API client is not configured.";
            status_message_ = std::nullopt;
        }
        bump_revision();
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_) {
            return false;
        }
        busy_ = true;
        error_message_ = std::nullopt;
        status_message_ = std::nullopt;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    std::lock_guard<std::mutex> worker_lock(worker_lifecycle_mutex_);
    if (operation_worker_.joinable()) {
        operation_worker_.join();
    }

    operation_worker_ = std::thread(
        [this,
         target_provider_id = std::move(provider_id),
         sanitized_api_key = trimmed_api_key,
         complete_callback = std::move(on_complete)]() {
            const ApiResult<ConnectResult> connect_result =
                connect_api_key_impl(target_provider_id, sanitized_api_key, true);
            if (complete_callback) {
                complete_callback(connect_result, snapshot());
            }
        });
    return true;
}

bool ProviderController::connect_ollama_async(
    std::string raw_server_url, OllamaConnectCompleteCallback on_complete) {
    const std::string trimmed_url = trim_whitespace(raw_server_url);
    if (trimmed_url.empty()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            error_message_ = "Enter an Ollama server URL (e.g. http://127.0.0.1:11434).";
            status_message_ = std::nullopt;
        }
        bump_revision();
        return false;
    }

    if (const auto validation_error = providers::validate_ollama_url(trimmed_url);
        validation_error.has_value()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            error_message_ = *validation_error;
            status_message_ = std::nullopt;
        }
        bump_revision();
        return false;
    }

    if (!api_client_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            error_message_ = "API client is not configured.";
            status_message_ = std::nullopt;
        }
        bump_revision();
        return false;
    }

    const std::string normalized_url = providers::normalize_ollama_url(trimmed_url);

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_) {
            return false;
        }
        busy_ = true;
        error_message_ = std::nullopt;
        status_message_ = std::nullopt;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    std::lock_guard<std::mutex> worker_lock(worker_lifecycle_mutex_);
    if (operation_worker_.joinable()) {
        operation_worker_.join();
    }

    operation_worker_ = std::thread(
        [this,
         server_url = normalized_url,
         complete_callback = std::move(on_complete)]() {
            const ApiResult<ConnectResult> connect_result =
                connect_ollama_impl(server_url, true);
            if (complete_callback) {
                complete_callback(connect_result, snapshot(), server_url);
            }
        });
    return true;
}

bool ProviderController::disconnect_async(
    std::int64_t connection_id, DisconnectCompleteCallback on_complete) {
    if (!api_client_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            error_message_ = "API client is not configured.";
            status_message_ = std::nullopt;
        }
        bump_revision();
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (busy_) {
            return false;
        }
        busy_ = true;
        error_message_ = std::nullopt;
        status_message_ = std::nullopt;
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    std::lock_guard<std::mutex> worker_lock(worker_lifecycle_mutex_);
    if (operation_worker_.joinable()) {
        operation_worker_.join();
    }

    operation_worker_ = std::thread(
        [this, connection_id, complete_callback = std::move(on_complete)]() {
            const bool succeeded = disconnect_impl(connection_id, true);
            if (complete_callback) {
                complete_callback(succeeded, snapshot());
            }
        });
    return true;
}

}  // namespace cowriter
