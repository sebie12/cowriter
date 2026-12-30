#pragma once

#include <bamboo/bamboo.hpp>

#include "core/app_state.hpp"

namespace cowriter::ui {

bamboo::Element build_chat_view(bamboo::Ui& ui, AppState& state);

}  // namespace cowriter::ui
