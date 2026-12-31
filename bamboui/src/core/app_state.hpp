#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "controllers/chat_controller.hpp"
#include "controllers/citations_controller.hpp"
#include "controllers/document_controller.hpp"
#include "controllers/instructions_controller.hpp"
#include "controllers/latex_controller.hpp"
#include "controllers/project_modal_controller.hpp"
#include "controllers/provider_controller.hpp"
#include "controllers/work_controller.hpp"
#include "core/api_client.hpp"
#include "core/theme.hpp"
#include "core/types.hpp"

namespace cowriter {

enum class WorkspaceTab {
    Landing,
    Chat,
    Work,
    Documents,
    Memories,
    Instructions,
    Citations,
    Settings,
};

inline const char* workspace_tab_label(WorkspaceTab tab) {
    switch (tab) {
        case WorkspaceTab::Landing: return "Home";
        case WorkspaceTab::Chat: return "Chat";
        case WorkspaceTab::Work: return "Work";
        case WorkspaceTab::Documents: return "Documents";
        case WorkspaceTab::Memories: return "Memories";
        case WorkspaceTab::Instructions: return "Instructions";
        case WorkspaceTab::Citations: return "Citations";
        case WorkspaceTab::Settings: return "Settings";
    }
    return "Home";
}

struct AppState {
    mutable std::mutex mu;
    std::shared_ptr<CowriterApi> api;

    // Composition-first OOP controllers (each encapsulates its own state & mutex)
    std::shared_ptr<ChatController> chat_controller;
    std::shared_ptr<ProviderController> provider_controller;
    std::shared_ptr<DocumentController> document_controller;
    std::shared_ptr<InstructionsController> instructions_controller;
    std::shared_ptr<ProjectModalController> project_modal_controller;
    std::shared_ptr<WorkController> work_controller;
    std::shared_ptr<CitationsController> citations_controller;
    std::shared_ptr<LatexController> latex_controller;

    // Navigation & layout
    WorkspaceTab active_tab = WorkspaceTab::Landing;
    bool sidebar_collapsed = false;
    bool dark_mode = true;
    bool settings_open = false;

    // Backend connectivity
    bool server_unreachable = false;
    bool loading_projects = false;
    std::optional<std::string> last_error;

    // Projects
    std::vector<Project> projects;
    std::optional<std::string> selected_project_id;
    std::map<std::string, std::vector<ProjectDocument>> documents_by_project;
    std::map<std::string, ConversationStats> stats_by_project;

    // Providers & models
    std::vector<SupportedProvider> supported_providers;
    std::vector<ProviderConnection> connections;
    std::map<std::int64_t, std::vector<ProviderModel>> models_by_connection;
    std::optional<std::int64_t> selected_connection_id;
    std::optional<std::string> selected_model_id;

    // Chat interaction state
    std::string chat_draft;
    bool chat_streaming = false;
    bool show_chat_stats = false;
    std::atomic<bool> cancel_chat_stream{false};
    std::optional<std::string> active_tool_phrase;

    // Settings form state
    std::string openai_api_key_input;
    std::string gemini_api_key_input;
    std::string ollama_url_input = "http://127.0.0.1:11434";
    std::optional<std::string> settings_status_message;
    std::optional<std::string> settings_error_message;
    bool settings_busy = false;

    explicit AppState(std::shared_ptr<CowriterApi> client = std::make_shared<CowriterApi>())
        : api(std::move(client)),
          chat_controller(std::make_shared<ChatController>(api)),
          provider_controller(std::make_shared<ProviderController>(api)),
          document_controller(std::make_shared<DocumentController>(api)),
          instructions_controller(std::make_shared<InstructionsController>(api)),
          project_modal_controller(std::make_shared<ProjectModalController>(api)),
          work_controller(std::make_shared<WorkController>(api)),
          citations_controller(std::make_shared<CitationsController>(api)),
          latex_controller(std::make_shared<LatexController>()) {}

    Palette palette() const {
        return dark_mode ? Palette::dark_palette() : Palette::light_palette();
    }

    const Project* selected_project_locked() const {
        if (!selected_project_id.has_value()) return nullptr;
        for (const auto& p : projects) {
            if (p.id == *selected_project_id) return &p;
        }
        return nullptr;
    }

    Project* selected_project_mut_locked() {
        if (!selected_project_id.has_value()) return nullptr;
        for (auto& p : projects) {
            if (p.id == *selected_project_id) return &p;
        }
        return nullptr;
    }
};

}  // namespace cowriter
