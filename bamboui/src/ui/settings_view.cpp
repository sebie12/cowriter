#include "ui/settings_view.hpp"

namespace cowriter::ui {

bamboo::Element build_settings_view(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;
    Palette pal;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        pal = state.palette();
    }
    return div()
        .flex_col()
        .size_full()
        .p_6()
        .gap_3()
        .bg(rgb(pal.bg.rgb))
        .child(
            ui.components().create("text", ui, Props{}.set("value", "Settings").set("size", 20.0)));
}

}  // namespace cowriter::ui
