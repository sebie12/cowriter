#include "ui/sidebar.hpp"

namespace cowriter::ui {

bamboo::Element build_sidebar(bamboo::Ui& ui, AppState& state) {
    using namespace bamboo;
    Palette pal;
    {
        std::lock_guard<std::mutex> lock(state.mu);
        pal = state.palette();
    }
    return div()
        .flex_col()
        .w(px(metrics::kSidebarWidth))
        .h(pct(100.0f))
        .p_4()
        .gap_2()
        .bg(rgb(pal.sidebar.rgb))
        .child(ui.components().create("text", ui, Props{}.set("value", "Cowriter").set("size", 18.0)));
}

}  // namespace cowriter::ui
