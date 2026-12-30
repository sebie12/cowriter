#include "ui/instructions_view.hpp"

#include "ui/shell.hpp"

namespace cowriter::ui {

InstructionsView::InstructionsView(AppState& app_state) : app_state_(app_state) {}

bamboo::Element InstructionsView::render(bamboo::Ui&) {
    using namespace bamboo;
    Palette palette;
    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
    }
    return div()
        .flex_col()
        .size_full()
        .p_6()
        .gap_3()
        .bg(to_bamboo_color(palette.bg))
        .child(
            ui_label("Instructions", 20.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
}

MemoriesView::MemoriesView(AppState& app_state) : app_state_(app_state) {}

bamboo::Element MemoriesView::render(bamboo::Ui&) {
    using namespace bamboo;
    Palette palette;
    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
    }
    return div()
        .flex_col()
        .size_full()
        .p_6()
        .gap_3()
        .bg(to_bamboo_color(palette.bg))
        .child(ui_label("Memories", 20.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
}

}  // namespace cowriter::ui
