#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "core/api_interface.hpp"
#include "core/types.hpp"

namespace cowriter {

struct ProviderSnapshot {
    std::vector<SupportedProvider> supported_providers;
    std::vector<ProviderConnection> connections;
    std::map<std::int64_t, std::vector<ProviderModel>> models_by_connection;
    bool busy = false;
    std::optional<std::string> status_message;
    std::optional<std::string> error_message;
};

class ProviderController {
public:
    explicit ProviderController(std::shared_ptr<IApiClient> api_client);

    ProviderSnapshot snapshot() const;

    bool refresh_all();
    ApiResult<ConnectResult> connect_api_key(
        const std::string& provider_id, const std::string& api_key);
    ApiResult<ConnectResult> connect_ollama(const std::string& raw_server_url);
    bool disconnect(std::int64_t connection_id);

private:
    std::shared_ptr<IApiClient> api_client_;
    mutable std::mutex mutex_;
    std::vector<SupportedProvider> supported_providers_;
    std::vector<ProviderConnection> connections_;
    std::map<std::int64_t, std::vector<ProviderModel>> models_by_connection_;
    bool busy_ = false;
    std::optional<std::string> status_message_;
    std::optional<std::string> error_message_;
};

}  // namespace cowriter
