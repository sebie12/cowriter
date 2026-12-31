#include <memory>

#include <bamboo/bamboo.hpp>

#include "core/app_state.hpp"
#include "core/prefs.hpp"
#include "ui/shell.hpp"

int main() {
    auto api = std::make_shared<cowriter::CowriterApi>();
    cowriter::AppState state(std::move(api));

    const auto preferences = cowriter::load_prefs();
    state.dark_mode = (preferences.appearance != "light");
    state.sidebar_collapsed = preferences.sidebar_collapsed;
    state.selected_project_id = preferences.last_project_id;
    state.selected_connection_id = preferences.last_connection_id;
    state.selected_model_id = preferences.last_model_id;
    state.show_chat_stats = preferences.chat_stats_open;
    cowriter::ui::set_app_zoom(preferences.zoom);

    bamboo::WindowOptions options;
    options.title = "Cowriter";
    options.width = 1280;
    options.height = 800;
    options.size_limits.min_width = 900;
    options.size_limits.min_height = 640;

    const auto theme = cowriter::ui::make_bamboo_theme(state.palette(), preferences.zoom);
    return bamboo::App::run(options, theme, [&state](bamboo::Ui& ui) {
        return cowriter::ui::build_shell(ui, state);
    });
}
