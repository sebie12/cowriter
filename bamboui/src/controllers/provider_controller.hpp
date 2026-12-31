#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/api_interface.hpp"
#include "core/types.hpp"

namespace cowriter {

struct OAuthSession {
    std::string provider_id;
    std::string attempt_id;
    std::string authorization_url;
    bool waiting = false;
    std::optional<std::string> error_message;
};

struct ProviderSnapshot {
    std::vector<SupportedProvider> supported_providers;
    std::vector<ProviderConnection> connections;
    std::map<std::int64_t, std::vector<ProviderModel>> models_by_connection;
    std::optional<OAuthSession> oauth_session;
    bool busy = false;
    bool has_loaded = false;
    std::optional<std::string> status_message;
    std::optional<std::string> error_message;
};

class ProviderController {
public:
    static inline constexpr std::chrono::milliseconds kDefaultOAuthPollInterval{2000};
    static inline constexpr std::size_t kDefaultOAuthMaxAttempts = 150;

    using RefreshCompleteCallback =
        std::function<void(bool succeeded, const ProviderSnapshot& snapshot)>;
    using ConnectCompleteCallback = std::function<void(
        const ApiResult<ConnectResult>& connect_result, const ProviderSnapshot& snapshot)>;
    using OllamaConnectCompleteCallback = std::function<void(
        const ApiResult<ConnectResult>& connect_result,
        const ProviderSnapshot& snapshot,
        const std::string& normalized_server_url)>;
    using DisconnectCompleteCallback =
        std::function<void(bool succeeded, const ProviderSnapshot& snapshot)>;

    explicit ProviderController(std::shared_ptr<IApiClient> api_client);
    ~ProviderController();

    ProviderController(const ProviderController&) = delete;
    ProviderController& operator=(const ProviderController&) = delete;
    ProviderController(ProviderController&&) = delete;
    ProviderController& operator=(ProviderController&&) = delete;

    // Pure selection helpers for keeping active provider/model choices valid across updates.
    static std::optional<std::string> pick_default_model_id(
        const std::map<std::int64_t, std::vector<ProviderModel>>& models_by_connection,
        std::int64_t connection_id);
    static void resolve_selected_model(
        const std::vector<ProviderConnection>& connections,
        const std::map<std::int64_t, std::vector<ProviderModel>>& models_by_connection,
        const std::optional<std::int64_t>& preferred_connection_id,
        std::optional<std::int64_t>& selected_connection_id,
        std::optional<std::string>& selected_model_id);

    ProviderSnapshot snapshot() const;
    void clear_status_message();
    void clear_error_message();
    void cancel_oauth();
    bool has_loaded() const;
    bool has_inflight_work() const;
    std::uint64_t revision() const;

    // Synchronous operations (callable directly in unit tests or worker threads).
    bool refresh_all();
    ApiResult<ConnectResult> connect_api_key(
        const std::string& provider_id, const std::string& api_key);
    ApiResult<ConnectResult> connect_ollama(const std::string& raw_server_url);
    ApiResult<ConnectResult> connect_oauth(const std::string& provider_id);
    ApiResult<OAuthConnectionStatus> poll_oauth_status(
        const std::string& provider_id, const std::string& attempt_id);
    bool disconnect(std::int64_t connection_id);

    // Controller-owned asynchronous dispatchers for UI views.
    bool ensure_loaded_async(RefreshCompleteCallback on_complete = {});
    bool refresh_all_async(RefreshCompleteCallback on_complete = {});
    bool connect_api_key_async(
        std::string provider_id,
        std::string api_key,
        ConnectCompleteCallback on_complete = {});
    bool connect_ollama_async(
        std::string raw_server_url, OllamaConnectCompleteCallback on_complete = {});
    bool connect_oauth_async(
        std::string provider_id,
        ConnectCompleteCallback on_complete = {},
        std::chrono::milliseconds poll_interval = kDefaultOAuthPollInterval,
        std::size_t max_attempts = kDefaultOAuthMaxAttempts);
    bool disconnect_async(
        std::int64_t connection_id, DisconnectCompleteCallback on_complete = {});

private:
    struct FetchedConnectionsData {
        bool succeeded = false;
        std::vector<ProviderConnection> connections;
        std::map<std::int64_t, std::vector<ProviderModel>> models_by_connection;
        std::optional<std::string> error_message;
    };

    FetchedConnectionsData fetch_connections_and_models() const;
    bool refresh_all_impl(bool already_marked_busy);
    ApiResult<ConnectResult> connect_api_key_impl(
        const std::string& provider_id,
        const std::string& trimmed_api_key,
        bool already_marked_busy);
    ApiResult<ConnectResult> connect_ollama_impl(
        const std::string& normalized_server_url, bool already_marked_busy);
    ApiResult<ConnectResult> connect_oauth_impl(
        const std::string& provider_id,
        bool already_marked_busy,
        bool poll_until_done,
        std::chrono::milliseconds poll_interval,
        std::size_t max_attempts);
    bool wait_for_oauth_cancel_or_timeout(std::chrono::milliseconds duration) const;
    bool disconnect_impl(std::int64_t connection_id, bool already_marked_busy);
    void bump_revision();

    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    std::vector<SupportedProvider> supported_providers_;
    std::vector<ProviderConnection> connections_;
    std::map<std::int64_t, std::vector<ProviderModel>> models_by_connection_;
    std::optional<OAuthSession> oauth_session_;
    bool busy_ = false;
    bool has_loaded_ = false;
    bool initial_load_started_ = false;
    std::optional<std::string> status_message_;
    std::optional<std::string> error_message_;
    std::atomic<bool> oauth_cancel_requested_{false};
    std::atomic<std::uint64_t> revision_{0};
    std::atomic<int> inflight_operations_{0};

    std::mutex worker_lifecycle_mutex_;
    std::thread operation_worker_;
};

}  // namespace cowriter
