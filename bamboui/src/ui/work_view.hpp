#pragma once

#include <string>

#include <bamboo/bamboo.hpp>

#include "core/app_state.hpp"

namespace cowriter::ui {

class WorkView {
public:
    explicit WorkView(AppState& app_state);
    bamboo::Element render(bamboo::Ui& ui);

private:
    bool resolve_is_latex_project(const Project& project);

    AppState& app_state_;
    std::string cached_project_id_;
    std::string cached_project_path_;
    bool cached_is_latex_project_ = false;
};

}  // namespace cowriter::ui
