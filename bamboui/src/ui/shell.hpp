#pragma once

#include <initializer_list>
#include <string>
#include <string_view>

#include <bamboo/bamboo.hpp>

#include "core/app_state.hpp"

namespace cowriter::ui {

bamboo::Theme make_bamboo_theme(const Palette& palette, float zoom_level = 1.0f);
bamboo::Element build_shell(bamboo::Ui& ui, AppState& state);

float app_zoom();
void set_app_zoom(float zoom_level);
void step_app_zoom(AppState& state, bamboo::Ui& ui, int direction);
bool is_sidebar_effectively_collapsed(const AppState& state, float viewport_width);
bool close_sidebar_popovers();

struct SidebarSplitConfig {
    const char* split_key = "cowriter_sidebar_split";
    float default_ratio = 0.21f;
    float min_sidebar_width = 180.0f;
    float min_content_width = 320.0f;
    float handle_thickness = 6.0f;
    float line_thickness = 1.0f;
    float content_frame_inset = 8.0f;
};

inline constexpr SidebarSplitConfig kSidebarSplitConfig{};

// Shared chrome helpers used by shell, sidebar, and landing views.
bamboo::Color to_bamboo_color(RgbHex color);
bamboo::Element svg_icon(const char* svg_markup, float size, bamboo::Color tint);
bamboo::Element ui_label(
    std::string_view label_text,
    float size,
    bamboo::Color color,
    bamboo::FontWeight weight = bamboo::FontWeight::Regular);
bamboo::Element shortcut_chips(
    std::initializer_list<std::string_view> keys, const Palette& palette);

void trigger_refresh(AppState& state, bamboo::Ui& ui, bool include_providers = false);
void select_project_and_open(AppState& state, bamboo::Ui& ui, const std::string& project_id);
void select_workspace_tab(AppState& state, bamboo::Ui& ui, WorkspaceTab tab);
void open_landing(AppState& state, bamboo::Ui& ui);
void toggle_settings(AppState& state, bamboo::Ui& ui);
void toggle_dark_mode(AppState& state, bamboo::Ui& ui);
void toggle_sidebar_collapsed(AppState& state, bamboo::Ui& ui);
void open_new_project_modal(AppState& state, bamboo::Ui& ui);

std::string format_display_path(const std::string& raw_path);
std::string format_relative_time(const std::string& iso_timestamp);

namespace icons {
inline constexpr const char* kQuill =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="-6 -3 66 74" fill="none" stroke="#fff" stroke-width="5" stroke-linecap="round" stroke-linejoin="round"><path d="M46 3 C 50 1 54 1 53 6 C 48 18 40 30 29 40 C 23 45 17 47 12 47 C 13 39 22 24 46 3 Z"/><path fill="#fff" d="M12 47 C 13 39 22 24 46 3 C 43 13 27 31 12 47 Z"/><path d="M12 47 L 3 68"/></svg>)";
inline constexpr const char* kPanel =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><rect x="1.5" y="2" width="13" height="12" rx="2" stroke="#fff" stroke-width="1.3"/><path d="M5.5 2v12" stroke="#fff" stroke-width="1.3"/></svg>)";
inline constexpr const char* kChat =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M3 2.5h10A1.5 1.5 0 0 1 14.5 4v6a1.5 1.5 0 0 1-1.5 1.5H7.5L4 14v-2.5H3A1.5 1.5 0 0 1 1.5 10V4A1.5 1.5 0 0 1 3 2.5Z" stroke="#fff" stroke-width="1.3" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kPen =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M10.5 2.5 13.5 5.5 5.5 13.5H2.5v-3l8-8Z" stroke="#fff" stroke-width="1.3" stroke-linejoin="round"/><path d="m9 4 3 3" stroke="#fff" stroke-width="1.3"/></svg>)";
inline constexpr const char* kFile =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M4 1.5h5l3 3V14H4V1.5Z" stroke="#fff" stroke-width="1.3" stroke-linejoin="round"/><path d="M9 1.5v3h3" stroke="#fff" stroke-width="1.3" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kNotebook =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><rect x="3.5" y="1.5" width="10" height="13" rx="1.5" stroke="#fff" stroke-width="1.3"/><path d="M2 4.5h3M2 8h3M2 11.5h3" stroke="#fff" stroke-width="1.3" stroke-linecap="round"/><path d="M7.5 5h3.5M7.5 7.5h3.5" stroke="#fff" stroke-width="1.3" stroke-linecap="round"/></svg>)";
inline constexpr const char* kBrief =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M5.5 2.5H4A1.5 1.5 0 0 0 2.5 4v8.5A1.5 1.5 0 0 0 4 14h8a1.5 1.5 0 0 0 1.5-1.5V4A1.5 1.5 0 0 0 12 2.5h-1.5" stroke="#fff" stroke-width="1.3" stroke-linejoin="round"/><rect x="5.5" y="1.5" width="5" height="2.5" rx="0.75" stroke="#fff" stroke-width="1.3"/><path d="M5.5 7h5M5.5 9.5h5M5.5 12h3" stroke="#fff" stroke-width="1.3" stroke-linecap="round"/></svg>)";
inline constexpr const char* kCite =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M4.5 2.5h-2v11h2M11.5 2.5h2v11h-2" stroke="#fff" stroke-width="1.3" stroke-linecap="round" stroke-linejoin="round"/><path d="M6.5 6h3M6.5 8h3M6.5 10h2" stroke="#fff" stroke-width="1.3" stroke-linecap="round"/></svg>)";
inline constexpr const char* kSettings =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><circle cx="8" cy="8" r="2" stroke="#fff" stroke-width="1.3"/><path d="M6.12 3.47 L6.80 1.82 L9.20 1.82 L9.88 3.47 L11.52 2.78 L13.22 4.48 L12.53 6.12 L14.18 6.80 L14.18 9.20 L12.53 9.88 L13.22 11.52 L11.52 13.22 L9.88 12.53 L9.20 14.18 L6.80 14.18 L6.12 12.53 L4.48 13.22 L2.78 11.52 L3.47 9.88 L1.82 9.20 L1.82 6.80 L3.47 6.12 L2.78 4.48 L4.48 2.78 L6.12 3.47Z" stroke="#fff" stroke-width="1.2" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kAppearance =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><circle cx="8" cy="8" r="5.5" stroke="#fff" stroke-width="1.3"/><path d="M8 2.5a5.5 5.5 0 0 1 0 11z" fill="#fff"/></svg>)";
inline constexpr const char* kWarning =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M8 2 14.5 13.5h-13L8 2Z" stroke="#fff" stroke-width="1.3" stroke-linejoin="round"/><path d="M8 6.5v3" stroke="#fff" stroke-width="1.3" stroke-linecap="round"/><circle cx="8" cy="11.6" r=".8" fill="#fff"/></svg>)";
inline constexpr const char* kRefresh =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M13 5.5A5.5 5.5 0 1 0 13.2 10" stroke="#fff" stroke-width="1.3" stroke-linecap="round"/><path d="M10.5 5.5H13V3" stroke="#fff" stroke-width="1.3" stroke-linecap="round" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kProjects =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><rect x="2" y="4.5" width="10" height="9.5" rx="1.5" stroke="#fff" stroke-width="1.3"/><path d="M4.5 2h8A1.5 1.5 0 0 1 14 3.5V11" stroke="#fff" stroke-width="1.3" stroke-linecap="round"/></svg>)";
inline constexpr const char* kFolder =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M1.5 4.5A1.5 1.5 0 0 1 3 3h3l1.5 1.5H13A1.5 1.5 0 0 1 14.5 6v6A1.5 1.5 0 0 1 13 13.5H3A1.5 1.5 0 0 1 1.5 12V4.5Z" stroke="#fff" stroke-width="1.3" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kFolderPlus =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M1.5 4.5A1.5 1.5 0 0 1 3 3h3l1.5 1.5H13A1.5 1.5 0 0 1 14.5 6v6A1.5 1.5 0 0 1 13 13.5H3A1.5 1.5 0 0 1 1.5 12V4.5Z" stroke="#fff" stroke-width="1.3" stroke-linejoin="round"/><path d="M8 7v4M6 9h4" stroke="#fff" stroke-width="1.3" stroke-linecap="round"/></svg>)";
inline constexpr const char* kPlus =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M8 3v10M3 8h10" stroke="#fff" stroke-width="1.4" stroke-linecap="round"/></svg>)";
inline constexpr const char* kSearch =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><circle cx="7" cy="7" r="4.5" stroke="#fff" stroke-width="1.3"/><path d="m10.5 10.5 3 3" stroke="#fff" stroke-width="1.3" stroke-linecap="round"/></svg>)";
inline constexpr const char* kHelp =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><circle cx="8" cy="8" r="6.5" stroke="#fff" stroke-width="1.3"/><path d="M6.2 6.2a1.9 1.9 0 1 1 2.6 1.75c-.5.22-.8.6-.8 1.15v.4" stroke="#fff" stroke-width="1.3" stroke-linecap="round"/><circle cx="8" cy="11.6" r="0.8" fill="#fff"/></svg>)";
inline constexpr const char* kLocal =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><rect x="3" y="3" width="10" height="7.5" rx="1" stroke="#fff" stroke-width="1.3"/><path d="M1.5 13h13" stroke="#fff" stroke-width="1.3" stroke-linecap="round"/></svg>)";
inline constexpr const char* kCloud =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="M4.5 12.5a3 3 0 0 1-.4-5.97A4 4 0 0 1 11.8 6 2.75 2.75 0 0 1 11.75 12.5H4.5Z" stroke="#fff" stroke-width="1.3" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kChevronRight =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="m6 4 4 4-4 4" stroke="#fff" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"/></svg>)";
inline constexpr const char* kClose =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><path d="m4 4 8 8M12 4l-8 8" stroke="#fff" stroke-width="1.4" stroke-linecap="round"/></svg>)";
inline constexpr const char* kStatusRunning =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><circle cx="8" cy="8" r="6.25" stroke="#fff" stroke-width="1.5" stroke-opacity="0.35"/><path d="M8 1.75a6.25 6.25 0 0 1 6.25 6.25" stroke="#fff" stroke-width="1.5" stroke-linecap="round"/></svg>)";
inline constexpr const char* kStatusFailed =
    R"(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" fill="none"><circle cx="8" cy="8" r="6.25" stroke="#fff" stroke-width="1.5"/><path d="m5.8 5.8 4.4 4.4m0-4.4-4.4 4.4" stroke="#fff" stroke-width="1.5" stroke-linecap="round"/></svg>)";
}  // namespace icons

}  // namespace cowriter::ui
