#pragma once

#include <bamboo/bamboo.hpp>

#include "core/app_state.hpp"

namespace cowriter::ui {

class WorkView {
public:
    explicit WorkView(AppState& app_state);
    bamboo::Element render(bamboo::Ui& ui);

private:
    AppState& app_state_;
};

}  // namespace cowriter::ui
