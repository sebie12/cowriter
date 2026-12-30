#include "core/providers.hpp"

#include <cctype>
#include <cstdint>
#include <string_view>

namespace cowriter::providers {

namespace {

std::string trim_whitespace(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
        text.remove_suffix(1);
    }
    return std::string(text);
}

std::string to_lower_ascii(std::string_view text) {
    std::string lowercase_text;
    lowercase_text.reserve(text.size());
    for (unsigned char character : text) {
        lowercase_text.push_back(static_cast<char>(std::tolower(character)));
    }
    return lowercase_text;
}

bool is_valid_scheme_character(unsigned char character) {
    return std::isalnum(character) || character == '+' || character == '-' || character == '.';
}

bool is_ipv4_loopback(std::string_view host) {
    std::vector<std::string_view> octets;
    std::size_t segment_start = 0;
    while (true) {
        const auto dot_index = host.find('.', segment_start);
        if (dot_index == std::string_view::npos) {
            octets.push_back(host.substr(segment_start));
            break;
        }
        octets.push_back(host.substr(segment_start, dot_index - segment_start));
        segment_start = dot_index + 1;
    }

    if (octets.size() != 4 || octets[0] != "127") {
        return false;
    }
    for (const auto octet : octets) {
        if (octet.empty() || octet.size() > 3) {
            return false;
        }
        std::uint32_t octet_value = 0;
        for (unsigned char digit_character : octet) {
            if (!std::isdigit(digit_character)) {
                return false;
            }
            octet_value = octet_value * 10 + static_cast<std::uint32_t>(digit_character - '0');
        }
        if (octet_value > 255) {
            return false;
        }
    }
    return true;
}

bool is_valid_port(std::string_view port_digits) {
    if (port_digits.empty()) {
        return true;
    }
    if (port_digits.size() > 5) {
        return false;
    }
    std::uint32_t port_number = 0;
    for (unsigned char digit_character : port_digits) {
        if (!std::isdigit(digit_character)) {
            return false;
        }
        port_number = port_number * 10 + static_cast<std::uint32_t>(digit_character - '0');
    }
    return port_number <= 65535;
}

}  // namespace

std::string provider_display_name(const std::string& provider_id) {
    const std::string normalized_provider_id = to_lower_ascii(trim_whitespace(provider_id));
    if (normalized_provider_id == "openai") {
        return "OpenAI";
    }
    if (normalized_provider_id == "gemini" || normalized_provider_id == "google" ||
        normalized_provider_id == "google_gemini") {
        return "Google Gemini";
    }
    if (normalized_provider_id == "ollama") {
        return "Ollama";
    }
    return provider_id;
}

std::optional<std::string> validate_ollama_url(const std::string& raw_url) {
    static constexpr const char* kInvalidServerUrlMessage = "Enter a valid server URL.";

    const std::string trimmed_url = trim_whitespace(raw_url);
    const auto scheme_separator_index = trimmed_url.find("://");
    if (scheme_separator_index == std::string::npos) {
        return kInvalidServerUrlMessage;
    }

    const std::string_view raw_scheme(trimmed_url.data(), scheme_separator_index);
    const std::string lowercase_scheme = to_lower_ascii(raw_scheme);
    if (lowercase_scheme != "http" && lowercase_scheme != "https") {
        if (raw_scheme.empty()) {
            return kInvalidServerUrlMessage;
        }
        for (unsigned char scheme_character : raw_scheme) {
            if (!is_valid_scheme_character(scheme_character)) {
                return kInvalidServerUrlMessage;
            }
        }
        return "Use an HTTP or HTTPS URL.";
    }

    const std::string_view after_scheme(trimmed_url.data() + scheme_separator_index + 3,
                                        trimmed_url.size() - (scheme_separator_index + 3));
    const auto path_or_query_index = after_scheme.find_first_of("/?#");
    const std::string_view authority = (path_or_query_index == std::string_view::npos)
                                           ? after_scheme
                                           : after_scheme.substr(0, path_or_query_index);
    const std::string_view path_or_query = (path_or_query_index == std::string_view::npos)
                                               ? std::string_view{}
                                               : after_scheme.substr(path_or_query_index);

    if (authority.find('@') != std::string_view::npos) {
        return "Do not include credentials in the server URL.";
    }

    std::string_view host;
    std::string_view port;
    if (!authority.empty() && authority.front() == '[') {
        const auto closing_bracket_index = authority.find(']', 1);
        if (closing_bracket_index == std::string_view::npos) {
            return kInvalidServerUrlMessage;
        }
        host = authority.substr(0, closing_bracket_index + 1);
        port = authority.substr(closing_bracket_index + 1);
    } else {
        const auto port_separator_index = authority.rfind(':');
        if (port_separator_index != std::string_view::npos) {
            host = authority.substr(0, port_separator_index);
            port = authority.substr(port_separator_index);
        } else {
            host = authority;
        }
    }

    if (host.empty()) {
        return kInvalidServerUrlMessage;
    }

    if (!port.empty()) {
        if (port.front() != ':' || !is_valid_port(port.substr(1))) {
            return kInvalidServerUrlMessage;
        }
    }

    const std::string lowercase_host = to_lower_ascii(host);
    if (lowercase_host != "localhost" && lowercase_host != "[::1]" &&
        !is_ipv4_loopback(lowercase_host)) {
        return "Use an Ollama server running on this computer.";
    }

    if (!path_or_query.empty() && path_or_query != "/") {
        return "Enter only the server address, without a path, query, or fragment.";
    }

    return std::nullopt;
}

std::string normalize_ollama_url(const std::string& raw_url) {
    std::string normalized_url = trim_whitespace(raw_url);
    if (normalized_url.empty()) {
        return kDefaultOllamaUrl;
    }

    if (normalized_url.find("://") == std::string::npos) {
        normalized_url = "http://" + normalized_url;
    }

    const auto scheme_separator_index = normalized_url.find("://");
    const std::string lowercase_scheme =
        to_lower_ascii(std::string_view(normalized_url.data(), scheme_separator_index));
    std::string after_scheme = normalized_url.substr(scheme_separator_index + 3);

    const auto path_or_query_index = after_scheme.find_first_of("/?#");
    std::string authority = (path_or_query_index == std::string::npos)
                                ? after_scheme
                                : after_scheme.substr(0, path_or_query_index);
    std::string path_or_query = (path_or_query_index == std::string::npos)
                                    ? std::string{}
                                    : after_scheme.substr(path_or_query_index);

    if (!authority.empty() && authority.front() == '[') {
        if (const auto closing_bracket_index = authority.find(']', 1);
            closing_bracket_index != std::string::npos) {
            authority =
                to_lower_ascii(std::string_view(authority.data(), closing_bracket_index + 1)) +
                authority.substr(closing_bracket_index + 1);
        }
    } else if (const auto port_separator_index = authority.rfind(':');
               port_separator_index != std::string::npos) {
        authority = to_lower_ascii(std::string_view(authority.data(), port_separator_index)) +
                    authority.substr(port_separator_index);
    } else {
        authority = to_lower_ascii(authority);
    }

    while (!path_or_query.empty() && path_or_query.back() == '/') {
        path_or_query.pop_back();
    }

    return lowercase_scheme + "://" + authority + path_or_query;
}

std::vector<ProviderModel> filter_chat_models(const std::vector<ProviderModel>& models) {
    std::vector<ProviderModel> chat_models;
    chat_models.reserve(models.size());
    for (const auto& model : models) {
        if (model.can_use_tools()) {
            chat_models.push_back(model);
        }
    }
    return chat_models;
}

std::string display_model_name(const ProviderModel& model) {
    std::string model_name;
    if (model.name.has_value()) {
        model_name = trim_whitespace(*model.name);
    }
    if (model_name.empty()) {
        model_name = model.id;
    }

    constexpr std::string_view kHuggingFacePrefix = "hf.co/";
    if (model_name.size() > kHuggingFacePrefix.size() &&
        model_name.compare(0, kHuggingFacePrefix.size(), kHuggingFacePrefix) == 0) {
        const auto organization_slash_index = model_name.find('/', kHuggingFacePrefix.size());
        if (organization_slash_index != std::string::npos &&
            organization_slash_index > kHuggingFacePrefix.size() &&
            organization_slash_index + 1 < model_name.size()) {
            return model_name.substr(organization_slash_index + 1);
        }
    }
    return model_name;
}

std::string format_model_label(const ProviderModel& model) {
    const std::string display_name = display_model_name(model);
    if (model.parameter_size.has_value()) {
        const std::string trimmed_parameter_size = trim_whitespace(*model.parameter_size);
        if (!trimmed_parameter_size.empty()) {
            return display_name + " (" + trimmed_parameter_size + ")";
        }
    }
    return display_name;
}

}  // namespace cowriter::providers
