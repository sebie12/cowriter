#pragma once

#include <optional>
#include <string>
#include <vector>

#include "core/types.hpp"

namespace cowriter::providers {

inline constexpr const char* kDefaultOllamaUrl = "http://127.0.0.1:11434";

std::string provider_display_name(const std::string& provider_id);
std::optional<std::string> validate_ollama_url(const std::string& raw_url);
std::string normalize_ollama_url(const std::string& raw_url);
std::vector<ProviderModel> filter_chat_models(const std::vector<ProviderModel>& models);
std::string display_model_name(const ProviderModel& model);
std::string format_model_label(const ProviderModel& model);

}  // namespace cowriter::providers
