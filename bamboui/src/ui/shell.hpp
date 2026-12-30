#pragma once

#include <bamboo/bamboo.hpp>

#include "core/app_state.hpp"

namespace cowriter::ui {

bamboo::Theme make_bamboo_theme(const Palette& palette);
bamboo::Element build_shell(bamboo::Ui& ui, AppState& state);

}  // namespace cowriter::ui
