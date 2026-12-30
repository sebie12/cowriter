#include "ui/landing.hpp"

namespace cowriter::ui {

bamboo::Element build_landing(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;
    Palette pal;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        pal = state.palette();
    }
    return div()
        .flex_col()
        .size_full()
        .p_8()
        .gap_3()
        .bg(rgb(pal.bg.rgb))
        .child(
            ui.components().create(
                "text", ui, Props{}.set("value", "Cowriter (BamboUI)").set("size", 24.0)));
}

}  // namespace cowriter::ui
