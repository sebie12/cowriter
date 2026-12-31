#include "controllers/provider_controller.hpp"

#include <utility>

namespace cowriter {

ProviderController::ProviderController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {}

ProviderSnapshot ProviderController::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return ProviderSnapshot{
        .supported_providers = supported_providers_,
        .connections = connections_,
        .models_by_connection = models_by_connection_,
        .busy = busy_,
        .status_message = status_message_,
        .error_message = error_message_,
    };
}

bool ProviderController::refresh_all() { return false; }

ApiResult<ConnectResult> ProviderController::connect_api_key(
    const std::string&, const std::string&) {
    return ApiResult<ConnectResult>::failure(0, "not implemented");
}

ApiResult<ConnectResult> ProviderController::connect_ollama(const std::string&) {
    return ApiResult<ConnectResult>::failure(0, "not implemented");
}

bool ProviderController::disconnect(std::int64_t) { return false; }

}  // namespace cowriter
