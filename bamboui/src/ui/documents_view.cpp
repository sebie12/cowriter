#include "ui/documents_view.hpp"

#include "ui/shell.hpp"

namespace cowriter::ui {

DocumentsView::DocumentsView(AppState& app_state) : app_state_(app_state) {}

bamboo::Element DocumentsView::render(bamboo::Ui&) {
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
        .child(ui_label("Documents", 20.0f, to_bamboo_color(palette.text), FontWeight::SemiBold));
}

}  // namespace cowriter::ui
