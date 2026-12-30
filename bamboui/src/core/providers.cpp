#include "core/providers.hpp"

namespace cowriter::providers {

std::string provider_display_name(const std::string& provider_id) { return provider_id; }
std::optional<std::string> validate_ollama_url(const std::string&) { return std::nullopt; }
std::string normalize_ollama_url(const std::string& raw_url) { return raw_url; }
std::vector<ProviderModel> filter_chat_models(const std::vector<ProviderModel>& models) {
    return models;
}
std::string format_model_label(const ProviderModel& model) {
    return model.name.value_or(model.id);
}

}  // namespace cowriter::providers
