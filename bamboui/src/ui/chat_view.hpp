#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <bamboo/bamboo.hpp>

#include "controllers/chat_controller.hpp"
#include "core/app_state.hpp"
#include "core/conversation.hpp"

namespace cowriter::ui {

class ChatView {
public:
    explicit ChatView(AppState& app_state);
    bamboo::Element render(bamboo::Ui& ui);

private:
    struct ModelChoice {
        std::int64_t connection_id = 0;
        std::string provider_id;
        std::string model_id;
        std::string display_label;
    };

    struct ViewModel {
        Palette palette;
        bool has_project = false;
        std::string project_id;
        std::string project_title;
        std::vector<conversation::GroupedReply> grouped_replies;
        std::optional<ConversationStats> project_stats;
        std::vector<ModelChoice> model_choices;
        std::optional<std::size_t> active_model_index;
        std::string chat_draft;
        bool chat_streaming = false;
        bool show_chat_stats = false;
        std::optional<std::string> active_tool_phrase;
        std::optional<std::string> error_message;
    };

    ViewModel build_view_model() const;
    bamboo::Element render_floating_toolbar(
        bamboo::Ui& ui, const ViewModel& view_model, bool confirming_delete) const;
    bamboo::Element render_error_banner(bamboo::Ui& ui, const ViewModel& view_model) const;
    bamboo::Element render_timeline(bamboo::Ui& ui, const ViewModel& view_model) const;
    bamboo::Element render_message_actions(
        bamboo::Ui& ui, const Message& message, const Palette& palette) const;
    bamboo::Element render_tool_call_row(
        bamboo::Ui& ui,
        const std::string& fallback_key,
        const ToolCall& tool_call,
        const Palette& palette) const;
    bamboo::Element render_sources_strip(
        bamboo::Ui& ui,
        const std::string& message_id,
        const std::vector<conversation::SourceCard>& source_cards,
        const Palette& palette) const;
    bamboo::Element render_composer_footer(bamboo::Ui& ui, const ViewModel& view_model) const;
    bamboo::Element render_stats_panel(bamboo::Ui& ui, const ViewModel& view_model) const;

    void dispatch_send_message(bamboo::Ui& ui) const;
    void dispatch_stop_streaming(bamboo::Ui& ui) const;
    void dispatch_clear_conversation(bamboo::Ui& ui, const std::string& project_id) const;
    void dispatch_refresh_stats(bamboo::Ui& ui, const std::string& project_id) const;

    AppState& app_state_;
};

// Compatibility entry point for shell.cpp.
bamboo::Element build_chat_view(bamboo::Ui& ui, AppState& state);

}  // namespace cowriter::ui
