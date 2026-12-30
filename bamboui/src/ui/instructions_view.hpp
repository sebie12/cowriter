#pragma once

#include <bamboo/bamboo.hpp>

#include "core/app_state.hpp"

namespace cowriter::ui {

class InstructionsView {
public:
    explicit InstructionsView(AppState& app_state);
    bamboo::Element render(bamboo::Ui& ui);

private:
    AppState& app_state_;
};

class MemoriesView {
public:
    explicit MemoriesView(AppState& app_state);
    bamboo::Element render(bamboo::Ui& ui);

private:
    AppState& app_state_;
};

}  // namespace cowriter::ui
