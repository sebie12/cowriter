#pragma once

#include <bamboo/bamboo.hpp>

#include "core/app_state.hpp"

namespace cowriter::ui {

class SidebarView {
public:
    explicit SidebarView(AppState& state);

    bamboo::Element render(bamboo::Ui& ui);

private:
    AppState& state_;
};

bamboo::Element build_sidebar(bamboo::Ui& ui, AppState& state);

}  // namespace cowriter::ui
