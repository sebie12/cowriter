#include "core/prefs.hpp"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

namespace cowriter {

namespace {

bool is_valid_appearance(const std::string& value) {
    return value == "dark" || value == "light" || value == "system";
}

void sanitize_prefs(DesktopPrefs& prefs) {
    if (prefs.last_project_id.has_value() && prefs.last_project_id->empty()) {
        prefs.last_project_id = std::nullopt;
    }
    if (prefs.last_connection_id.has_value() && *prefs.last_connection_id <= 0) {
        prefs.last_connection_id = std::nullopt;
    }
    if (prefs.last_model_id.has_value() && prefs.last_model_id->empty()) {
        prefs.last_model_id = std::nullopt;
    }
    if (!is_valid_appearance(prefs.appearance)) {
        prefs.appearance = "dark";
    }
    if (!std::isfinite(prefs.sidebar_ratio) || prefs.sidebar_ratio <= 0.0f ||
        prefs.sidebar_ratio >= 1.0f) {
        prefs.sidebar_ratio = 0.21f;
    }
}

}  // namespace

std::filesystem::path default_prefs_path() {
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg != '\0') {
        return std::filesystem::path(xdg) / "cowriter" / "desktop-prefs.json";
    }
    if (const char* home = std::getenv("HOME"); home && *home != '\0') {
        return std::filesystem::path(home) / ".config" / "cowriter" / "desktop-prefs.json";
    }
    return "desktop-prefs.json";
}

DesktopPrefs load_prefs(const std::filesystem::path& path) {
    DesktopPrefs prefs;
    if (path.empty()) {
        return prefs;
    }

    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return prefs;
    }

    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in.is_open()) {
        return prefs;
    }

    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (!in.good() && !in.eof()) {
        return prefs;
    }

    const auto parsed = nlohmann::json::parse(buffer.str(), nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        return prefs;
    }

    if (auto it = parsed.find("last_project_id"); it != parsed.end() && it->is_string()) {
        prefs.last_project_id = it->get<std::string>();
    }
    if (auto it = parsed.find("last_connection_id");
        it != parsed.end() && it->is_number_integer()) {
        prefs.last_connection_id = it->get<std::int64_t>();
    }
    if (auto it = parsed.find("last_model_id"); it != parsed.end() && it->is_string()) {
        prefs.last_model_id = it->get<std::string>();
    }
    if (auto it = parsed.find("appearance"); it != parsed.end() && it->is_string()) {
        prefs.appearance = it->get<std::string>();
    }
    if (auto it = parsed.find("sidebar_collapsed"); it != parsed.end() && it->is_boolean()) {
        prefs.sidebar_collapsed = it->get<bool>();
    }
    if (auto it = parsed.find("sidebar_ratio"); it != parsed.end() && it->is_number()) {
        prefs.sidebar_ratio = static_cast<float>(it->get<double>());
    }

    sanitize_prefs(prefs);
    return prefs;
}

bool save_prefs(const DesktopPrefs& prefs, const std::filesystem::path& path) {
    if (path.empty()) {
        return false;
    }

    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
        return false;
    }

    const auto parent = path.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) {
            return false;
        }
    }

    DesktopPrefs sanitized = prefs;
    sanitize_prefs(sanitized);

    nlohmann::json payload = nlohmann::json::object();
    payload["last_project_id"] =
        sanitized.last_project_id.has_value() ? nlohmann::json(*sanitized.last_project_id) : nullptr;
    payload["last_connection_id"] = sanitized.last_connection_id.has_value()
                                        ? nlohmann::json(*sanitized.last_connection_id)
                                        : nullptr;
    payload["last_model_id"] =
        sanitized.last_model_id.has_value() ? nlohmann::json(*sanitized.last_model_id) : nullptr;
    payload["appearance"] = sanitized.appearance;
    payload["sidebar_collapsed"] = sanitized.sidebar_collapsed;
    payload["sidebar_ratio"] = sanitized.sidebar_ratio;

    const std::string serialized = payload.dump(2) + "\n";

    std::filesystem::path temp_path = path;
    temp_path += ".tmp";

    {
        std::ofstream out(temp_path, std::ios::out | std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            return false;
        }
        out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
        out.flush();
        if (!out.good()) {
            out.close();
            std::filesystem::remove(temp_path, ec);
            return false;
        }
    }

    std::filesystem::rename(temp_path, path, ec);
    if (ec) {
        std::filesystem::remove(temp_path, ec);
        return false;
    }
    return true;
}

}  // namespace cowriter
