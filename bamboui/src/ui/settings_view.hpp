#pragma once

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <bamboo/bamboo.hpp>

#include "controllers/provider_controller.hpp"
#include "core/app_state.hpp"

namespace cowriter::ui {

class SettingsView {
public:
    explicit SettingsView(AppState& app_state);
    bamboo::Element render(bamboo::Ui& ui);

private:
    struct ViewModel {
        Palette palette;
        bool dark_mode = true;
        bool busy = false;
        std::vector<ProviderConnection> connections;
        std::map<std::int64_t, std::vector<ProviderModel>> models_by_connection;
        std::string openai_api_key;
        std::string gemini_api_key;
        std::string ollama_server_url;
        std::optional<std::string> status_message;
        std::optional<std::string> error_message;
    };

    ViewModel build_view_model() const;
    bamboo::Element render_header(bamboo::Ui& ui, const ViewModel& view_model) const;
    bamboo::Element render_feedback_banners(bamboo::Ui& ui, const ViewModel& view_model) const;
    bamboo::Element render_appearance_card(bamboo::Ui& ui, const ViewModel& view_model) const;
    bamboo::Element render_provider_card(
        bamboo::Ui& ui,
        const ViewModel& view_model,
        const std::string& provider_id,
        const std::string& title,
        const std::string& subtitle,
        const std::string& field_label,
        bamboo::Element input_field,
        const std::string& connect_label,
        std::function<void()> on_connect) const;

    void apply_appearance(bamboo::Ui& ui, bool dark_mode) const;
    void dispatch_refresh_providers(bamboo::Ui& ui) const;
    void dispatch_connect_api_key(bamboo::Ui& ui, const std::string& provider_id) const;
    void dispatch_connect_ollama(bamboo::Ui& ui) const;
    void dispatch_disconnect_provider(bamboo::Ui& ui, std::int64_t connection_id) const;

    AppState& app_state_;
};

// Compatibility entry point for shell.cpp.
bamboo::Element build_settings_view(bamboo::Ui& ui, AppState& state);

}  // namespace cowriter::ui
