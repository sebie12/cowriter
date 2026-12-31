#pragma once

#include <cstdint>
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
        std::optional<std::int64_t> selected_connection_id;
        std::optional<std::string> selected_model_id;
        std::string openai_api_key;
        std::string gemini_api_key;
        std::string ollama_server_url;
        std::optional<std::string> status_message;
        std::optional<std::string> error_message;
    };

    ViewModel build_view_model() const;
    bamboo::Element render_sidebar(
        bamboo::Ui& ui, const ViewModel& view_model, const std::string& active_section) const;
    bamboo::Element render_feedback_banners(bamboo::Ui& ui, const ViewModel& view_model) const;
    bamboo::Element render_ai_model_section(
        bamboo::Ui& ui, const ViewModel& view_model, const std::string& panel_provider_id) const;
    bamboo::Element render_place_card(
        bamboo::Ui& ui,
        const ViewModel& view_model,
        const std::string& provider_id,
        const std::string& title,
        bool is_local,
        const std::string& privacy_summary) const;
    bamboo::Element render_models_section(bamboo::Ui& ui, const ViewModel& view_model) const;
    bamboo::Element render_appearance_section(bamboo::Ui& ui, const ViewModel& view_model) const;
    bamboo::Element render_provider_panel(
        bamboo::Ui& ui, const ViewModel& view_model, const std::string& provider_id) const;

    void apply_appearance(bamboo::Ui& ui, bool dark_mode) const;
    void select_connection(bamboo::Ui& ui, std::int64_t connection_id) const;
    void select_model(
        bamboo::Ui& ui, std::int64_t connection_id, const std::string& model_id) const;
    void dispatch_refresh_providers(bamboo::Ui& ui) const;
    void dispatch_connect_api_key(bamboo::Ui& ui, const std::string& provider_id) const;
    void dispatch_connect_ollama(bamboo::Ui& ui) const;
    void dispatch_disconnect_provider(bamboo::Ui& ui, std::int64_t connection_id) const;

    AppState& app_state_;
};

// Compatibility entry point for shell.cpp.
bamboo::Element build_settings_view(bamboo::Ui& ui, AppState& state);

}  // namespace cowriter::ui
