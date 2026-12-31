#include "controllers/provider_controller.hpp"

#include <algorithm>
#include <string_view>
#include <utility>

#include "core/providers.hpp"
#include "core/text_utils.hpp"

namespace cowriter {

ProviderController::ProviderController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {}

ProviderController::~ProviderController() {
    oauth_cancel_requested_.store(true, std::memory_order_release);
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
        .oauth_session = oauth_session_,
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

void ProviderController::cancel_oauth() {
    oauth_cancel_requested_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        oauth_session_ = std::nullopt;
        if (busy_) {
            status_message_ = "Sign-in cancelled.";
        }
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
    return connect_api_key_impl(provider_id, TextUtils::trim(api_key), false);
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
    const std::string trimmed_url = TextUtils::trim(raw_server_url);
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

bool ProviderController::wait_for_oauth_cancel_or_timeout(
    std::chrono::milliseconds duration) const {
    constexpr std::chrono::milliseconds kSleepSlice{50};
    auto remaining = duration;
    while (remaining.count() > 0) {
        if (oauth_cancel_requested_.load(std::memory_order_acquire)) {
            return true;
        }
        const auto slice = std::min(remaining, kSleepSlice);
        std::this_thread::sleep_for(slice);
        remaining -= slice;
    }
    return oauth_cancel_requested_.load(std::memory_order_acquire);
}

ApiResult<ConnectResult> ProviderController::connect_oauth_impl(
    const std::string& provider_id,
    bool already_marked_busy,
    bool poll_until_done,
    std::chrono::milliseconds poll_interval,
    std::size_t max_attempts) {
    const std::string display_name = providers::provider_display_name(provider_id);

    if (!api_client_) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (already_marked_busy) {
                busy_ = false;
            }
            oauth_session_ = std::nullopt;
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
        oauth_session_ = std::nullopt;
        oauth_cancel_requested_.store(false, std::memory_order_release);
        inflight_operations_.fetch_add(1, std::memory_order_acq_rel);
    }
    bump_revision();

    ConnectProviderInput connect_input;
    connect_input.provider_id = provider_id;
    connect_input.auth_method = ConnectableAuthMethod::OAuth;

    const ApiResult<ConnectResult> connect_result = api_client_->connect_provider(connect_input);
    if (!connect_result.ok()) {
        const std::string failure_message =
            connect_result.error.has_value() ? connect_result.error->message
                                             : ("Failed to start sign-in for " + display_name + ".");
        {
            std::lock_guard<std::mutex> lock(mutex_);
            busy_ = false;
            oauth_session_ = OAuthSession{
                .provider_id = provider_id,
                .attempt_id = {},
                .authorization_url = {},
                .waiting = false,
                .error_message = failure_message,
            };
            error_message_ = failure_message;
            status_message_ = std::nullopt;
        }
        inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        bump_revision();
        return connect_result;
    }

    if (connect_result.value->connected.has_value()) {
        FetchedConnectionsData fetched_connections = fetch_connections_and_models();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (fetched_connections.succeeded) {
                connections_ = std::move(fetched_connections.connections);
                models_by_connection_ = std::move(fetched_connections.models_by_connection);
                has_loaded_ = true;
            }
            oauth_session_ = std::nullopt;
            busy_ = false;
            status_message_ = display_name + " connected.";
            error_message_ = std::nullopt;
        }
        inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        bump_revision();
        return connect_result;
    }

    if (!connect_result.value->authorize.has_value()) {
        const std::string invalid_message =
            "The backend did not return a sign-in URL for " + display_name + ".";
        {
            std::lock_guard<std::mutex> lock(mutex_);
            busy_ = false;
            oauth_session_ = OAuthSession{
                .provider_id = provider_id,
                .attempt_id = {},
                .authorization_url = {},
                .waiting = false,
                .error_message = invalid_message,
            };
            error_message_ = invalid_message;
            status_message_ = std::nullopt;
        }
        inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        bump_revision();
        return ApiResult<ConnectResult>::failure(502, invalid_message);
    }

    const ProviderAuthorization& authorization = *connect_result.value->authorize;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        oauth_session_ = OAuthSession{
            .provider_id = authorization.provider_id.empty() ? provider_id
                                                             : authorization.provider_id,
            .attempt_id = authorization.attempt_id,
            .authorization_url = authorization.authorization_url,
            .waiting = true,
            .error_message = std::nullopt,
        };
        if (!poll_until_done) {
            busy_ = false;
        }
        error_message_ = std::nullopt;
        status_message_ = std::nullopt;
    }
    bump_revision();

    if (!poll_until_done) {
        inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        return connect_result;
    }

    const std::string target_provider =
        authorization.provider_id.empty() ? provider_id : authorization.provider_id;
    const std::string target_attempt = authorization.attempt_id;

    bool oauth_connected = false;
    std::optional<std::string> oauth_error;
    for (std::size_t attempt = 0; attempt < max_attempts; ++attempt) {
        if (wait_for_oauth_cancel_or_timeout(poll_interval)) {
            std::lock_guard<std::mutex> lock(mutex_);
            oauth_session_ = std::nullopt;
            busy_ = false;
            error_message_ = std::nullopt;
            inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
            bump_revision();
            return ApiResult<ConnectResult>::failure(499, "Sign-in cancelled.");
        }

        const ApiResult<OAuthConnectionStatus> status_result =
            api_client_->poll_oauth_status(target_provider, target_attempt);
        if (!status_result.ok()) {
            oauth_error = status_result.error.has_value()
                              ? status_result.error->message
                              : ("Failed to check sign-in status for " + display_name + ".");
            break;
        }

        if (status_result.value->status == OAuthState::Connected) {
            oauth_connected = true;
            break;
        }
        if (status_result.value->status == OAuthState::Error) {
            oauth_error =
                status_result.value->error.has_value() && !status_result.value->error->empty()
                    ? *status_result.value->error
                    : "The provider reported an authentication error. Start sign-in again to retry.";
            break;
        }
    }

    if (oauth_connected) {
        FetchedConnectionsData fetched_connections = fetch_connections_and_models();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (fetched_connections.succeeded) {
                connections_ = std::move(fetched_connections.connections);
                models_by_connection_ = std::move(fetched_connections.models_by_connection);
                has_loaded_ = true;
            }
            oauth_session_ = std::nullopt;
            busy_ = false;
            status_message_ = display_name + " connected.";
            error_message_ = std::nullopt;
        }
        inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
        bump_revision();
        return connect_result;
    }

    const std::string final_error =
        oauth_error.has_value()
            ? *oauth_error
            : "Provider sign-in is still pending. Complete it in your browser, then refresh "
              "providers.";
    {
        std::lock_guard<std::mutex> lock(mutex_);
        oauth_session_ = OAuthSession{
            .provider_id = target_provider,
            .attempt_id = target_attempt,
            .authorization_url = authorization.authorization_url,
            .waiting = false,
            .error_message = final_error,
        };
        busy_ = false;
        error_message_ = final_error;
        status_message_ = std::nullopt;
    }
    inflight_operations_.fetch_sub(1, std::memory_order_acq_rel);
    bump_revision();
    return ApiResult<ConnectResult>::failure(oauth_error.has_value() ? 500 : 408, final_error);
}

ApiResult<ConnectResult> ProviderController::connect_oauth(const std::string& provider_id) {
    return connect_oauth_impl(
        provider_id, false, false, kDefaultOAuthPollInterval, kDefaultOAuthMaxAttempts);
}

ApiResult<OAuthConnectionStatus> ProviderController::poll_oauth_status(
    const std::string& provider_id, const std::string& attempt_id) {
    if (!api_client_) {
        return ApiResult<OAuthConnectionStatus>::failure(0, "API client is not configured.");
    }

    const ApiResult<OAuthConnectionStatus> status_result =
        api_client_->poll_oauth_status(provider_id, attempt_id);
    if (!status_result.ok()) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (oauth_session_.has_value()) {
            oauth_session_->waiting = false;
            oauth_session_->error_message = status_result.error.has_value()
                                                ? status_result.error->message
                                                : "Failed to check sign-in status.";
        }
        error_message_ = status_result.error.has_value() ? status_result.error->message
                                                         : "Failed to check sign-in status.";
        bump_revision();
        return status_result;
    }

    if (status_result.value->status == OAuthState::Connected) {
        FetchedConnectionsData fetched_connections = fetch_connections_and_models();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (fetched_connections.succeeded) {
                connections_ = std::move(fetched_connections.connections);
                models_by_connection_ = std::move(fetched_connections.models_by_connection);
                has_loaded_ = true;
            }
            oauth_session_ = std::nullopt;
            status_message_ = providers::provider_display_name(provider_id) + " connected.";
            error_message_ = std::nullopt;
        }
        bump_revision();
    } else if (status_result.value->status == OAuthState::Error) {
        const std::string error_text =
            status_result.value->error.has_value() && !status_result.value->error->empty()
                ? *status_result.value->error
                : "The provider reported an authentication error. Start sign-in again to retry.";
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (oauth_session_.has_value()) {
                oauth_session_->waiting = false;
                oauth_session_->error_message = error_text;
            }
            error_message_ = error_text;
            status_message_ = std::nullopt;
        }
        bump_revision();
    }

    return status_result;
}

bool ProviderController::connect_oauth_async(
    std::string provider_id,
    ConnectCompleteCallback on_complete,
    std::chrono::milliseconds poll_interval,
    std::size_t max_attempts) {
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
        oauth_session_ = OAuthSession{
            .provider_id = provider_id,
            .attempt_id = {},
            .authorization_url = {},
            .waiting = true,
            .error_message = std::nullopt,
        };
        oauth_cancel_requested_.store(false, std::memory_order_release);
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
         complete_callback = std::move(on_complete),
         poll_interval,
         max_attempts]() {
            const ApiResult<ConnectResult> connect_result = connect_oauth_impl(
                target_provider_id, true, true, poll_interval, max_attempts);
            if (complete_callback) {
                complete_callback(connect_result, snapshot());
            }
        });
    return true;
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
    const std::string trimmed_api_key = TextUtils::trim(api_key);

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
    const std::string trimmed_url = TextUtils::trim(raw_server_url);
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
