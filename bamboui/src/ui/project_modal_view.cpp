#include "ui/project_modal_view.hpp"

#include "ui/shell.hpp"

namespace cowriter::ui {

ProjectModalView::ProjectModalView(AppState& app_state) : app_state_(app_state) {}

bamboo::Element ProjectModalView::render(bamboo::Ui&) {
    using namespace bamboo;
    Palette palette;
    {
        std::lock_guard<std::mutex> lock(app_state_.mu);
        palette = app_state_.palette();
    }
    return div()
        .absolute()
        .top(0.0f)
        .left(0.0f)
        .size_full()
        .index(kOverlayIndex)
        .flex()
        .items_center()
        .justify_center()
        .bg(rgba(0x000000, 128))
        .child(
            div()
                .flex_col()
                .w(px(520.0f))
                .p_6()
                .gap_3()
                .rounded(metrics::kRadiusLg)
                .bg(to_bamboo_color(palette.dialog))
                .border(1.0f, to_bamboo_color(palette.dialog_border))
                .child(ui_label(
                    "New Project", 18.0f, to_bamboo_color(palette.text), FontWeight::SemiBold)));
}

}  // namespace cowriter::ui
