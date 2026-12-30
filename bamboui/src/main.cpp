#include <memory>

#include <bamboo/bamboo.hpp>

#include "core/app_state.hpp"
#include "core/prefs.hpp"
#include "ui/shell.hpp"

int main() {
    auto api = std::make_shared<cowriter::CowriterApi>();
    cowriter::AppState state(std::move(api));

    const auto prefs = cowriter::load_prefs();
    state.dark_mode = (prefs.appearance != "light");
    state.sidebar_collapsed = prefs.sidebar_collapsed;

    bamboo::WindowOptions options;
    options.title = "Cowriter";
    options.width = 1280;
    options.height = 800;

    const auto theme = cowriter::ui::make_bamboo_theme(state.palette());
    return bamboo::App::run(options, theme, [&state](bamboo::Ui& ui) {
        return cowriter::ui::build_shell(ui, state);
    });
}
