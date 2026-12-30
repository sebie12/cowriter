#pragma once

#include <bamboo/bamboo.hpp>

#include "core/app_state.hpp"

namespace cowriter::ui {

class ProjectModalView {
public:
    explicit ProjectModalView(AppState& app_state);
    bamboo::Element render(bamboo::Ui& ui);

private:
    AppState& app_state_;
};

}  // namespace cowriter::ui
