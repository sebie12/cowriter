#include "core/providers.hpp"

#include <cctype>
#include <cstdint>
#include <string_view>

namespace cowriter::providers {

namespace {

std::string trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
        s.remove_suffix(1);
    }
    return std::string(s);
}

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char ch : s) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

bool is_valid_scheme_char(unsigned char ch) {
    return std::isalnum(ch) || ch == '+' || ch == '-' || ch == '.';
}

bool is_ipv4_loopback(std::string_view host) {
    std::vector<std::string_view> parts;
    std::size_t start = 0;
    while (true) {
        const auto dot = host.find('.', start);
        if (dot == std::string_view::npos) {
            parts.push_back(host.substr(start));
            break;
        }
        parts.push_back(host.substr(start, dot - start));
        start = dot + 1;
    }

    if (parts.size() != 4 || parts[0] != "127") {
        return false;
    }
    for (const auto part : parts) {
        if (part.empty() || part.size() > 3) {
            return false;
        }
        std::uint32_t value = 0;
        for (unsigned char ch : part) {
            if (!std::isdigit(ch)) {
                return false;
            }
            value = value * 10 + static_cast<std::uint32_t>(ch - '0');
        }
        if (value > 255) {
            return false;
        }
    }
    return true;
}

bool is_valid_port(std::string_view digits) {
    if (digits.empty()) {
        return true;
    }
    if (digits.size() > 5) {
        return false;
    }
    std::uint32_t value = 0;
    for (unsigned char ch : digits) {
        if (!std::isdigit(ch)) {
            return false;
        }
        value = value * 10 + static_cast<std::uint32_t>(ch - '0');
    }
    return value <= 65535;
}

}  // namespace

std::string provider_display_name(const std::string& provider_id) {
    const std::string key = to_lower_ascii(trim(provider_id));
    if (key == "openai") {
        return "OpenAI";
    }
    if (key == "gemini" || key == "google" || key == "google_gemini") {
        return "Google Gemini";
    }
    if (key == "ollama") {
        return "Ollama";
    }
    return provider_id;
}

std::optional<std::string> validate_ollama_url(const std::string& raw_url) {
    static constexpr const char* kInvalid = "Enter a valid server URL.";

    const std::string value = trim(raw_url);
    const auto sep = value.find("://");
    if (sep == std::string::npos) {
        return kInvalid;
    }

    const std::string_view scheme_view(value.data(), sep);
    const std::string scheme = to_lower_ascii(scheme_view);
    if (scheme != "http" && scheme != "https") {
        if (scheme_view.empty()) {
            return kInvalid;
        }
        for (unsigned char ch : scheme_view) {
            if (!is_valid_scheme_char(ch)) {
                return kInvalid;
            }
        }
        return "Use an HTTP or HTTPS URL.";
    }

    const std::string_view rest(value.data() + sep + 3, value.size() - (sep + 3));
    const auto tail_pos = rest.find_first_of("/?#");
    const std::string_view authority =
        (tail_pos == std::string_view::npos) ? rest : rest.substr(0, tail_pos);
    const std::string_view tail =
        (tail_pos == std::string_view::npos) ? std::string_view{} : rest.substr(tail_pos);

    if (authority.find('@') != std::string_view::npos) {
        return "Do not include credentials in the server URL.";
    }

    std::string_view host;
    std::string_view port;
    if (!authority.empty() && authority.front() == '[') {
        const auto close = authority.find(']', 1);
        if (close == std::string_view::npos) {
            return kInvalid;
        }
        host = authority.substr(0, close + 1);
        port = authority.substr(close + 1);
    } else {
        const auto colon = authority.rfind(':');
        if (colon != std::string_view::npos) {
            host = authority.substr(0, colon);
            port = authority.substr(colon);
        } else {
            host = authority;
        }
    }

    if (host.empty()) {
        return kInvalid;
    }

    if (!port.empty()) {
        if (port.front() != ':' || !is_valid_port(port.substr(1))) {
            return kInvalid;
        }
    }

    const std::string lower_host = to_lower_ascii(host);
    if (lower_host != "localhost" && lower_host != "[::1]" && !is_ipv4_loopback(lower_host)) {
        return "Use an Ollama server running on this computer.";
    }

    if (!tail.empty() && tail != "/") {
        return "Enter only the server address, without a path, query, or fragment.";
    }

    return std::nullopt;
}

std::string normalize_ollama_url(const std::string& raw_url) {
    std::string value = trim(raw_url);
    if (value.empty()) {
        return kDefaultOllamaUrl;
    }

    if (value.find("://") == std::string::npos) {
        value = "http://" + value;
    }

    const auto sep = value.find("://");
    const std::string scheme = to_lower_ascii(std::string_view(value.data(), sep));
    std::string rest = value.substr(sep + 3);

    const auto tail_pos = rest.find_first_of("/?#");
    std::string authority =
        (tail_pos == std::string::npos) ? rest : rest.substr(0, tail_pos);
    std::string tail = (tail_pos == std::string::npos) ? std::string{} : rest.substr(tail_pos);

    if (!authority.empty() && authority.front() == '[') {
        if (const auto close = authority.find(']', 1); close != std::string::npos) {
            authority = to_lower_ascii(std::string_view(authority.data(), close + 1)) +
                        authority.substr(close + 1);
        }
    } else if (const auto colon = authority.rfind(':'); colon != std::string::npos) {
        authority = to_lower_ascii(std::string_view(authority.data(), colon)) +
                    authority.substr(colon);
    } else {
        authority = to_lower_ascii(authority);
    }

    while (!tail.empty() && tail.back() == '/') {
        tail.pop_back();
    }

    return scheme + "://" + authority + tail;
}

std::vector<ProviderModel> filter_chat_models(const std::vector<ProviderModel>& models) {
    std::vector<ProviderModel> result;
    result.reserve(models.size());
    for (const auto& model : models) {
        if (model.can_use_tools()) {
            result.push_back(model);
        }
    }
    return result;
}

std::string display_model_name(const ProviderModel& model) {
    std::string name;
    if (model.name.has_value()) {
        name = trim(*model.name);
    }
    if (name.empty()) {
        name = model.id;
    }

    constexpr std::string_view kHfPrefix = "hf.co/";
    if (name.size() > kHfPrefix.size() && name.compare(0, kHfPrefix.size(), kHfPrefix) == 0) {
        const auto slash = name.find('/', kHfPrefix.size());
        if (slash != std::string::npos && slash > kHfPrefix.size() && slash + 1 < name.size()) {
            return name.substr(slash + 1);
        }
    }
    return name;
}

std::string format_model_label(const ProviderModel& model) {
    const std::string base = display_model_name(model);
    if (model.parameter_size.has_value()) {
        const std::string size = trim(*model.parameter_size);
        if (!size.empty()) {
            return base + " (" + size + ")";
        }
    }
    return base;
}

}  // namespace cowriter::providers
