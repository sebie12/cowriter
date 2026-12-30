#include "core/prefs.hpp"

#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

namespace cowriter {

namespace {

bool is_valid_appearance(const std::string& appearance_mode) {
    return appearance_mode == "dark" || appearance_mode == "light" || appearance_mode == "system";
}

void sanitize_preferences(DesktopPrefs& preferences) {
    if (preferences.last_project_id.has_value() && preferences.last_project_id->empty()) {
        preferences.last_project_id = std::nullopt;
    }
    if (preferences.last_connection_id.has_value() && *preferences.last_connection_id <= 0) {
        preferences.last_connection_id = std::nullopt;
    }
    if (preferences.last_model_id.has_value() && preferences.last_model_id->empty()) {
        preferences.last_model_id = std::nullopt;
    }
    if (!is_valid_appearance(preferences.appearance)) {
        preferences.appearance = "dark";
    }
    if (!std::isfinite(preferences.sidebar_ratio) || preferences.sidebar_ratio <= 0.0f ||
        preferences.sidebar_ratio >= 1.0f) {
        preferences.sidebar_ratio = 0.21f;
    }
}

}  // namespace

std::filesystem::path default_prefs_path() {
    if (const char* xdg_config_home = std::getenv("XDG_CONFIG_HOME");
        xdg_config_home && *xdg_config_home != '\0') {
        return std::filesystem::path(xdg_config_home) / "cowriter" / "desktop-prefs.json";
    }
    if (const char* home_directory = std::getenv("HOME");
        home_directory && *home_directory != '\0') {
        return std::filesystem::path(home_directory) / ".config" / "cowriter" /
               "desktop-prefs.json";
    }
    return "desktop-prefs.json";
}

DesktopPrefs load_prefs(const std::filesystem::path& file_path) {
    DesktopPrefs preferences;
    if (file_path.empty()) {
        return preferences;
    }

    std::error_code filesystem_error;
    if (!std::filesystem::is_regular_file(file_path, filesystem_error) || filesystem_error) {
        return preferences;
    }

    std::ifstream input_stream(file_path, std::ios::in | std::ios::binary);
    if (!input_stream.is_open()) {
        return preferences;
    }

    std::ostringstream content_stream;
    content_stream << input_stream.rdbuf();
    if (!input_stream.good() && !input_stream.eof()) {
        return preferences;
    }

    const auto parsed_json = nlohmann::json::parse(content_stream.str(), nullptr, false);
    if (parsed_json.is_discarded() || !parsed_json.is_object()) {
        return preferences;
    }

    if (auto project_id_entry = parsed_json.find("last_project_id");
        project_id_entry != parsed_json.end() && project_id_entry->is_string()) {
        preferences.last_project_id = project_id_entry->get<std::string>();
    }
    if (auto connection_id_entry = parsed_json.find("last_connection_id");
        connection_id_entry != parsed_json.end() && connection_id_entry->is_number_integer()) {
        preferences.last_connection_id = connection_id_entry->get<std::int64_t>();
    }
    if (auto model_id_entry = parsed_json.find("last_model_id");
        model_id_entry != parsed_json.end() && model_id_entry->is_string()) {
        preferences.last_model_id = model_id_entry->get<std::string>();
    }
    if (auto appearance_entry = parsed_json.find("appearance");
        appearance_entry != parsed_json.end() && appearance_entry->is_string()) {
        preferences.appearance = appearance_entry->get<std::string>();
    }
    if (auto sidebar_collapsed_entry = parsed_json.find("sidebar_collapsed");
        sidebar_collapsed_entry != parsed_json.end() && sidebar_collapsed_entry->is_boolean()) {
        preferences.sidebar_collapsed = sidebar_collapsed_entry->get<bool>();
    }
    if (auto sidebar_ratio_entry = parsed_json.find("sidebar_ratio");
        sidebar_ratio_entry != parsed_json.end() && sidebar_ratio_entry->is_number()) {
        preferences.sidebar_ratio = static_cast<float>(sidebar_ratio_entry->get<double>());
    }

    sanitize_preferences(preferences);
    return preferences;
}

bool save_prefs(const DesktopPrefs& preferences, const std::filesystem::path& file_path) {
    if (file_path.empty()) {
        return false;
    }

    std::error_code filesystem_error;
    if (std::filesystem::is_directory(file_path, filesystem_error)) {
        return false;
    }

    const auto parent_directory = file_path.parent_path();
    if (!parent_directory.empty()) {
        std::filesystem::create_directories(parent_directory, filesystem_error);
        if (filesystem_error) {
            return false;
        }
    }

    DesktopPrefs sanitized_preferences = preferences;
    sanitize_preferences(sanitized_preferences);

    nlohmann::json serialized_json = nlohmann::json::object();
    serialized_json["last_project_id"] = sanitized_preferences.last_project_id.has_value()
                                             ? nlohmann::json(*sanitized_preferences.last_project_id)
                                             : nullptr;
    serialized_json["last_connection_id"] =
        sanitized_preferences.last_connection_id.has_value()
            ? nlohmann::json(*sanitized_preferences.last_connection_id)
            : nullptr;
    serialized_json["last_model_id"] = sanitized_preferences.last_model_id.has_value()
                                           ? nlohmann::json(*sanitized_preferences.last_model_id)
                                           : nullptr;
    serialized_json["appearance"] = sanitized_preferences.appearance;
    serialized_json["sidebar_collapsed"] = sanitized_preferences.sidebar_collapsed;
    serialized_json["sidebar_ratio"] = sanitized_preferences.sidebar_ratio;

    const std::string formatted_json = serialized_json.dump(2) + "\n";

    std::filesystem::path temporary_file_path = file_path;
    temporary_file_path += ".tmp";

    {
        std::ofstream output_stream(temporary_file_path,
                                    std::ios::out | std::ios::binary | std::ios::trunc);
        if (!output_stream.is_open()) {
            return false;
        }
        output_stream.write(formatted_json.data(),
                            static_cast<std::streamsize>(formatted_json.size()));
        output_stream.flush();
        if (!output_stream.good()) {
            output_stream.close();
            std::filesystem::remove(temporary_file_path, filesystem_error);
            return false;
        }
    }

    std::filesystem::rename(temporary_file_path, file_path, filesystem_error);
    if (filesystem_error) {
        std::filesystem::remove(temporary_file_path, filesystem_error);
        return false;
    }
    return true;
}

}  // namespace cowriter
