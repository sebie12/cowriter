#include "controllers/work_controller.hpp"

#include "core/text_utils.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string_view>
#include <utility>

namespace cowriter {

namespace {

struct ByteSpan {
    std::size_t start = 0;
    std::size_t end = 0;
};

struct TextDiffSpan {
    std::size_t start = 0;
    std::size_t old_end = 0;
    std::size_t new_end = 0;
};

std::string normalize_line_endings(std::string_view raw_text) {
    std::string normalized;
    normalized.reserve(raw_text.size());
    for (std::size_t index = 0; index < raw_text.size(); ++index) {
        const char current_character = raw_text[index];
        if (current_character == '\r') {
            if (index + 1 < raw_text.size() && raw_text[index + 1] == '\n') {
                ++index;
            }
            normalized.push_back('\n');
        } else {
            normalized.push_back(current_character);
        }
    }
    return normalized;
}

void collect_inline_text(const nlohmann::json& node_json, std::string& block_text) {
    if (!node_json.is_object()) {
        return;
    }

    const auto type_entry = node_json.find("type");
    const std::string node_type =
        (type_entry != node_json.end() && type_entry->is_string())
            ? type_entry->get<std::string>()
            : std::string{};

    if (node_type == "text") {
        const auto text_entry = node_json.find("text");
        if (text_entry != node_json.end() && text_entry->is_string()) {
            block_text += text_entry->get_ref<const std::string&>();
        }
        return;
    }

    if (node_type == "hardBreak") {
        block_text.push_back('\n');
        return;
    }

    const auto content_entry = node_json.find("content");
    if (content_entry != node_json.end() && content_entry->is_array()) {
        for (const auto& child_node : *content_entry) {
            collect_inline_text(child_node, block_text);
        }
    }
}

void collect_prosemirror_blocks(
    const nlohmann::json& node_json,
    std::vector<std::string>& extracted_blocks) {
    if (!node_json.is_object()) {
        return;
    }

    const auto type_entry = node_json.find("type");
    const std::string node_type =
        (type_entry != node_json.end() && type_entry->is_string())
            ? type_entry->get<std::string>()
            : std::string{};

    if (node_type == "paragraph" || node_type == "heading" || node_type == "codeBlock") {
        std::string block_text;
        const auto content_entry = node_json.find("content");
        if (content_entry != node_json.end() && content_entry->is_array()) {
            for (const auto& inline_node : *content_entry) {
                collect_inline_text(inline_node, block_text);
            }
        }
        extracted_blocks.push_back(std::move(block_text));
        return;
    }

    if (node_type == "horizontalRule") {
        return;
    }

    if (node_type == "text") {
        const auto text_entry = node_json.find("text");
        if (text_entry != node_json.end() && text_entry->is_string()) {
            extracted_blocks.push_back(text_entry->get<std::string>());
        }
        return;
    }

    // Container nodes: doc, blockquote, bulletList, orderedList, listItem, or unknown wrappers.
    const auto content_entry = node_json.find("content");
    if (content_entry != node_json.end() && content_entry->is_array()) {
        for (const auto& child_node : *content_entry) {
            collect_prosemirror_blocks(child_node, extracted_blocks);
        }
    }
}

std::optional<std::size_t> codepoint_index_to_byte_offset(
    std::string_view text,
    std::size_t target_codepoint_index) {
    std::size_t byte_offset = 0;
    std::size_t codepoint_index = 0;
    while (byte_offset < text.size() && codepoint_index < target_codepoint_index) {
        const unsigned char leading_byte = static_cast<unsigned char>(text[byte_offset]);
        std::size_t sequence_length = 1;
        if ((leading_byte & 0x80u) == 0x00u) {
            sequence_length = 1;
        } else if ((leading_byte & 0xE0u) == 0xC0u) {
            sequence_length = 2;
        } else if ((leading_byte & 0xF0u) == 0xE0u) {
            sequence_length = 3;
        } else if ((leading_byte & 0xF8u) == 0xF0u) {
            sequence_length = 4;
        }
        byte_offset = std::min(text.size(), byte_offset + sequence_length);
        ++codepoint_index;
    }
    if (codepoint_index == target_codepoint_index) {
        return byte_offset;
    }
    return std::nullopt;
}

std::optional<ByteSpan> locate_issue_byte_span(
    const std::string& draft_text,
    const ProofreadIssue& issue) {
    const bool has_quote = !issue.quote.empty();

    // 1. Direct byte offsets matching the quote (or without quote).
    if (issue.end > issue.start && issue.end <= draft_text.size()) {
        const std::string_view direct_slice(
            draft_text.data() + issue.start, issue.end - issue.start);
        if (!has_quote || direct_slice == issue.quote) {
            return ByteSpan{issue.start, issue.end};
        }
    }

    // 2. Unicode codepoint offsets (returned by the Python proofreading service).
    if (issue.end > issue.start) {
        const auto byte_start = codepoint_index_to_byte_offset(draft_text, issue.start);
        const auto byte_end = codepoint_index_to_byte_offset(draft_text, issue.end);
        if (byte_start.has_value() && byte_end.has_value() && *byte_end > *byte_start &&
            *byte_end <= draft_text.size()) {
            const std::string_view codepoint_slice(
                draft_text.data() + *byte_start, *byte_end - *byte_start);
            if (!has_quote || codepoint_slice == issue.quote) {
                return ByteSpan{*byte_start, *byte_end};
            }
        }
    }

    // 3. Fallback: search for exact quote occurrence closest to the hint offset.
    if (has_quote) {
        const std::size_t hint_offset = std::min(issue.start, draft_text.size());
        std::optional<std::size_t> best_match_offset;
        std::size_t best_distance = draft_text.size() + 1;

        std::size_t search_offset = 0;
        while (search_offset <= draft_text.size()) {
            const std::size_t match_offset = draft_text.find(issue.quote, search_offset);
            if (match_offset == std::string::npos) {
                break;
            }
            const std::size_t distance = (match_offset >= hint_offset)
                                             ? (match_offset - hint_offset)
                                             : (hint_offset - match_offset);
            if (distance < best_distance) {
                best_distance = distance;
                best_match_offset = match_offset;
            }
            search_offset = match_offset + 1;
        }

        if (best_match_offset.has_value()) {
            return ByteSpan{*best_match_offset, *best_match_offset + issue.quote.size()};
        }
    }

    return std::nullopt;
}

TextDiffSpan compute_text_diff(const std::string& previous_text, const std::string& updated_text) {
    const std::size_t min_length = std::min(previous_text.size(), updated_text.size());
    std::size_t prefix_length = 0;
    while (prefix_length < min_length &&
           previous_text[prefix_length] == updated_text[prefix_length]) {
        ++prefix_length;
    }

    const std::size_t max_suffix_length = min_length - prefix_length;
    std::size_t suffix_length = 0;
    while (suffix_length < max_suffix_length &&
           previous_text[previous_text.size() - 1 - suffix_length] ==
               updated_text[updated_text.size() - 1 - suffix_length]) {
        ++suffix_length;
    }

    return TextDiffSpan{
        .start = prefix_length,
        .old_end = previous_text.size() - suffix_length,
        .new_end = updated_text.size() - suffix_length,
    };
}

void push_undo_snapshot(std::vector<std::string>& undo_stack, std::string snapshot_text) {
    if (undo_stack.size() >= kWorkDraftConfig.max_undo_history) {
        undo_stack.erase(undo_stack.begin());
    }
    undo_stack.push_back(std::move(snapshot_text));
}

void reconcile_issues_after_edit(
    std::vector<ProofreadIssue>& issues,
    std::optional<std::string>& selected_issue_id,
    const std::string& previous_text,
    const std::string& updated_text,
    const TextDiffSpan& diff_span) {
    std::vector<ProofreadIssue> surviving_issues;
    surviving_issues.reserve(issues.size());

    for (auto& issue : issues) {
        const auto previous_span = locate_issue_byte_span(previous_text, issue);
        if (!previous_span.has_value()) {
            // Retain only if the quote still exists verbatim in the updated draft.
            if (!issue.quote.empty() && updated_text.find(issue.quote) != std::string::npos) {
                surviving_issues.push_back(std::move(issue));
            }
            continue;
        }

        const bool edit_overlaps_issue =
            diff_span.start < previous_span->end && diff_span.old_end > previous_span->start;
        const bool insertion_inside_issue =
            diff_span.start == diff_span.old_end && diff_span.start > previous_span->start &&
            diff_span.start < previous_span->end;
        if (edit_overlaps_issue || insertion_inside_issue) {
            continue;
        }

        std::size_t mapped_start = previous_span->start;
        std::size_t mapped_end = previous_span->end;
        if (diff_span.old_end <= previous_span->start) {
            mapped_start = previous_span->start - diff_span.old_end + diff_span.new_end;
            mapped_end = previous_span->end - diff_span.old_end + diff_span.new_end;
        }

        if (mapped_end <= updated_text.size() &&
            (issue.quote.empty() ||
             std::string_view(updated_text.data() + mapped_start, mapped_end - mapped_start) ==
                 issue.quote)) {
            issue.start = mapped_start;
            issue.end = mapped_end;
            surviving_issues.push_back(std::move(issue));
        }
    }

    issues = std::move(surviving_issues);

    if (selected_issue_id.has_value()) {
        const bool selection_still_exists = std::any_of(
            issues.begin(),
            issues.end(),
            [&](const ProofreadIssue& candidate) { return candidate.id == *selected_issue_id; });
        if (!selection_still_exists) {
            selected_issue_id = std::nullopt;
        }
    }
}

nlohmann::json build_paragraph_node(std::string_view paragraph_text) {
    nlohmann::json paragraph_node = {{"type", "paragraph"}};
    if (paragraph_text.empty()) {
        return paragraph_node;
    }

    nlohmann::json inline_nodes = nlohmann::json::array();
    std::size_t segment_start = 0;
    while (segment_start <= paragraph_text.size()) {
        const std::size_t newline_offset = paragraph_text.find('\n', segment_start);
        const bool has_newline = (newline_offset != std::string_view::npos);
        const std::size_t segment_end = has_newline ? newline_offset : paragraph_text.size();

        if (segment_end > segment_start) {
            inline_nodes.push_back({
                {"type", "text"},
                {"text", std::string(paragraph_text.substr(segment_start, segment_end - segment_start))},
            });
        }
        if (has_newline) {
            inline_nodes.push_back({{"type", "hardBreak"}});
            segment_start = newline_offset + 1;
        } else {
            break;
        }
    }

    if (!inline_nodes.empty()) {
        paragraph_node["content"] = std::move(inline_nodes);
    }
    return paragraph_node;
}

}  // namespace

WorkController::WorkController(std::shared_ptr<IApiClient> api_client)
    : api_client_(std::move(api_client)) {}

WorkController::~WorkController() {
    std::thread save_worker_to_join;
    std::thread proofread_worker_to_join;
    {
        std::lock_guard<std::mutex> worker_lock(worker_lifecycle_mutex_);
        save_worker_to_join = std::move(save_worker_);
        proofread_worker_to_join = std::move(proofread_worker_);
    }
    if (save_worker_to_join.joinable()) {
        save_worker_to_join.join();
    }
    if (proofread_worker_to_join.joinable()) {
        proofread_worker_to_join.join();
    }
}

std::string WorkController::extract_plain_text(const std::optional<nlohmann::json>& prosemirror_doc) {
    if (!prosemirror_doc.has_value() || prosemirror_doc->is_null() || !prosemirror_doc->is_object()) {
        return {};
    }

    std::vector<std::string> extracted_blocks;
    collect_prosemirror_blocks(*prosemirror_doc, extracted_blocks);

    std::string plain_text;
    for (std::size_t block_index = 0; block_index < extracted_blocks.size(); ++block_index) {
        if (block_index > 0) {
            plain_text += kWorkDraftConfig.block_separator;
        }
        plain_text += extracted_blocks[block_index];
    }
    return plain_text;
}

nlohmann::json WorkController::build_prosemirror_doc(const std::string& plain_text) {
    const std::string normalized_text = normalize_line_endings(plain_text);
    nlohmann::json content_nodes = nlohmann::json::array();
    if (normalized_text.empty()) {
        return nlohmann::json{{"type", "doc"}, {"content", std::move(content_nodes)}};
    }

    const std::string_view separator(kWorkDraftConfig.block_separator);
    const std::string_view remaining_view(normalized_text);
    std::size_t block_start = 0;

    while (block_start <= remaining_view.size()) {
        const std::size_t separator_offset = remaining_view.find(separator, block_start);
        const bool found_separator = (separator_offset != std::string_view::npos);
        const std::size_t block_end = found_separator ? separator_offset : remaining_view.size();
        const std::string_view paragraph_text =
            remaining_view.substr(block_start, block_end - block_start);
        content_nodes.push_back(build_paragraph_node(paragraph_text));

        if (!found_separator) {
            break;
        }
        block_start = separator_offset + separator.size();
    }

    return nlohmann::json{{"type", "doc"}, {"content", std::move(content_nodes)}};
}

std::size_t WorkController::count_words(const std::string& plain_text) {
    std::size_t word_total = 0;
    bool inside_word = false;
    for (unsigned char byte : plain_text) {
        if (std::isspace(byte) != 0) {
            inside_word = false;
        } else if (!inside_word) {
            inside_word = true;
            ++word_total;
        }
    }
    return word_total;
}

std::string WorkController::build_export_filename(const Project& project) {
    const std::string trimmed_title = TextUtils::trim(project.title);
    std::string slug;
    slug.reserve(trimmed_title.size());
    bool previous_was_separator = false;
    for (unsigned char byte : trimmed_title) {
        if (std::isalnum(byte) != 0) {
            slug.push_back(TextUtils::to_lower_ascii_char(static_cast<char>(byte)));
            previous_was_separator = false;
        } else if (byte == '_' || byte == '-' || std::isspace(byte) != 0) {
            if (!slug.empty() && !previous_was_separator) {
                slug.push_back('-');
                previous_was_separator = true;
            }
        }
    }
    while (!slug.empty() && slug.back() == '-') {
        slug.pop_back();
    }
    if (slug.empty()) {
        slug = "draft";
    }
    return slug + "-draft.txt";
}

std::int64_t WorkController::current_monotonic_ms() {
    const auto elapsed = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
}

WorkController::ProjectDraftState& WorkController::ensure_initialized_locked(
    const Project& project) {
    auto& draft_state = drafts_by_project_[project.id];
    if (!draft_state.initialized) {
        draft_state.initialized = true;
        draft_state.text = extract_plain_text(project.draft);
        draft_state.undo_stack.clear();
        draft_state.redo_stack.clear();
        draft_state.dirty = false;
        draft_state.autosave_pending = false;
        draft_state.last_edit_ms = 0;
        draft_state.has_reviewed = false;
        draft_state.issues.clear();
        draft_state.topic = std::nullopt;
        draft_state.essay_file = std::nullopt;
        draft_state.essay_truncated = false;
        draft_state.issue_filter = std::nullopt;
        draft_state.selected_issue_id = std::nullopt;
        draft_state.last_saved_at =
            project.updated_at.empty() ? std::nullopt : std::optional<std::string>(project.updated_at);
        ++draft_state.editor_revision;
    }
    return draft_state;
}

WorkDraftSnapshot WorkController::snapshot(const Project& project) const {
    std::lock_guard<std::mutex> lock(mutex_);
    WorkDraftSnapshot view_snapshot;
    view_snapshot.project_id = project.id;
    const auto draft_entry = drafts_by_project_.find(project.id);
    if (draft_entry != drafts_by_project_.end() && draft_entry->second.initialized) {
        const ProjectDraftState& draft_state = draft_entry->second;
        view_snapshot.plain_text = draft_state.text;
        view_snapshot.editor_revision = draft_state.editor_revision;
        view_snapshot.dirty = draft_state.dirty;
        view_snapshot.autosave_pending = draft_state.autosave_pending && draft_state.dirty;
        if (view_snapshot.autosave_pending) {
            const std::int64_t elapsed_ms = current_monotonic_ms() - draft_state.last_edit_ms;
            view_snapshot.autosave_remaining_ms =
                std::max<std::int64_t>(0, kWorkDraftConfig.autosave_delay_ms - elapsed_ms);
        }
        view_snapshot.has_reviewed = draft_state.has_reviewed;
        view_snapshot.can_undo = !draft_state.undo_stack.empty();
        view_snapshot.can_redo = !draft_state.redo_stack.empty();
        view_snapshot.word_count = count_words(draft_state.text);
        view_snapshot.issues = draft_state.issues;
        view_snapshot.topic = draft_state.topic;
        view_snapshot.essay_file = draft_state.essay_file;
        view_snapshot.essay_truncated = draft_state.essay_truncated;
        view_snapshot.issue_filter = draft_state.issue_filter;
        view_snapshot.selected_issue_id = draft_state.selected_issue_id;
        view_snapshot.last_saved_at = draft_state.last_saved_at;
    }
    view_snapshot.saving = saving_;
    view_snapshot.reviewing = reviewing_;
    view_snapshot.status_message = status_message_;
    view_snapshot.error_message = error_message_;
    return view_snapshot;
}

void WorkController::load_project_draft_if_needed(const Project& project) {
    if (project.id.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ensure_initialized_locked(project);
}

void WorkController::set_draft_text(const Project& project, std::string new_text) {
    set_draft_text_at(project, std::move(new_text), current_monotonic_ms());
}

void WorkController::set_draft_text_at(
    const Project& project,
    std::string new_text,
    std::int64_t now_ms) {
    if (project.id.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ProjectDraftState& draft_state = ensure_initialized_locked(project);
    if (draft_state.text == new_text) {
        return;
    }

    const std::string previous_text = draft_state.text;
    const TextDiffSpan diff_span = compute_text_diff(previous_text, new_text);
    push_undo_snapshot(draft_state.undo_stack, previous_text);
    draft_state.redo_stack.clear();
    draft_state.text = std::move(new_text);
    draft_state.dirty = true;
    draft_state.autosave_pending = true;
    draft_state.last_edit_ms = now_ms;
    status_message_ = std::nullopt;

    if (!draft_state.issues.empty()) {
        reconcile_issues_after_edit(
            draft_state.issues,
            draft_state.selected_issue_id,
            previous_text,
            draft_state.text,
            diff_span);
    }
}

bool WorkController::undo(const std::string& project_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto draft_entry = drafts_by_project_.find(project_id);
    if (draft_entry == drafts_by_project_.end() || !draft_entry->second.initialized ||
        draft_entry->second.undo_stack.empty()) {
        return false;
    }

    ProjectDraftState& draft_state = draft_entry->second;
    const std::string previous_text = draft_state.text;
    std::string restored_text = std::move(draft_state.undo_stack.back());
    draft_state.undo_stack.pop_back();
    draft_state.redo_stack.push_back(previous_text);

    const TextDiffSpan diff_span = compute_text_diff(previous_text, restored_text);
    draft_state.text = std::move(restored_text);
    draft_state.dirty = true;
    draft_state.autosave_pending = true;
    draft_state.last_edit_ms = current_monotonic_ms();
    ++draft_state.editor_revision;
    status_message_ = std::nullopt;

    if (!draft_state.issues.empty()) {
        reconcile_issues_after_edit(
            draft_state.issues,
            draft_state.selected_issue_id,
            previous_text,
            draft_state.text,
            diff_span);
    }
    return true;
}

bool WorkController::redo(const std::string& project_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto draft_entry = drafts_by_project_.find(project_id);
    if (draft_entry == drafts_by_project_.end() || !draft_entry->second.initialized ||
        draft_entry->second.redo_stack.empty()) {
        return false;
    }

    ProjectDraftState& draft_state = draft_entry->second;
    const std::string previous_text = draft_state.text;
    std::string restored_text = std::move(draft_state.redo_stack.back());
    draft_state.redo_stack.pop_back();
    push_undo_snapshot(draft_state.undo_stack, previous_text);

    const TextDiffSpan diff_span = compute_text_diff(previous_text, restored_text);
    draft_state.text = std::move(restored_text);
    draft_state.dirty = true;
    draft_state.autosave_pending = true;
    draft_state.last_edit_ms = current_monotonic_ms();
    ++draft_state.editor_revision;
    status_message_ = std::nullopt;

    if (!draft_state.issues.empty()) {
        reconcile_issues_after_edit(
            draft_state.issues,
            draft_state.selected_issue_id,
            previous_text,
            draft_state.text,
            diff_span);
    }
    return true;
}

void WorkController::select_issue(
    const std::string& project_id,
    std::optional<std::string> issue_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto draft_entry = drafts_by_project_.find(project_id);
    if (draft_entry == drafts_by_project_.end()) {
        return;
    }
    if (issue_id.has_value()) {
        const bool issue_exists = std::any_of(
            draft_entry->second.issues.begin(),
            draft_entry->second.issues.end(),
            [&](const ProofreadIssue& candidate) { return candidate.id == *issue_id; });
        if (!issue_exists) {
            return;
        }
    }
    draft_entry->second.selected_issue_id = std::move(issue_id);
}

void WorkController::set_issue_filter(
    const std::string& project_id,
    std::optional<IssueType> issue_filter) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto draft_entry = drafts_by_project_.find(project_id);
    if (draft_entry == drafts_by_project_.end()) {
        return;
    }
    draft_entry->second.issue_filter = issue_filter;
}

bool WorkController::apply_issue_suggestion(
    const Project& project,
    const std::string& issue_id) {
    if (project.id.empty() || issue_id.empty()) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    ProjectDraftState& draft_state = ensure_initialized_locked(project);

    const auto issue_entry = std::find_if(
        draft_state.issues.begin(),
        draft_state.issues.end(),
        [&](const ProofreadIssue& candidate) { return candidate.id == issue_id; });
    if (issue_entry == draft_state.issues.end() || !issue_entry->suggestion.has_value()) {
        return false;
    }

    const auto target_span = locate_issue_byte_span(draft_state.text, *issue_entry);
    if (!target_span.has_value()) {
        return false;
    }

    const std::string replacement_text = *issue_entry->suggestion;
    const std::string previous_text = draft_state.text;

    push_undo_snapshot(draft_state.undo_stack, previous_text);
    draft_state.redo_stack.clear();
    draft_state.text.replace(
        target_span->start, target_span->end - target_span->start, replacement_text);
    draft_state.dirty = true;
    draft_state.autosave_pending = true;
    draft_state.last_edit_ms = current_monotonic_ms();
    ++draft_state.editor_revision;
    status_message_ = std::nullopt;

    draft_state.issues.erase(issue_entry);
    if (draft_state.selected_issue_id == issue_id) {
        draft_state.selected_issue_id = std::nullopt;
    }

    const TextDiffSpan replacement_diff{
        .start = target_span->start,
        .old_end = target_span->end,
        .new_end = target_span->start + replacement_text.size(),
    };
    if (!draft_state.issues.empty()) {
        reconcile_issues_after_edit(
            draft_state.issues,
            draft_state.selected_issue_id,
            previous_text,
            draft_state.text,
            replacement_diff);
    }

    return true;
}

void WorkController::dismiss_issue(const std::string& project_id, const std::string& issue_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto draft_entry = drafts_by_project_.find(project_id);
    if (draft_entry == drafts_by_project_.end()) {
        return;
    }

    ProjectDraftState& draft_state = draft_entry->second;
    const auto removed_begin = std::remove_if(
        draft_state.issues.begin(),
        draft_state.issues.end(),
        [&](const ProofreadIssue& candidate) { return candidate.id == issue_id; });
    draft_state.issues.erase(removed_begin, draft_state.issues.end());

    if (draft_state.selected_issue_id == issue_id) {
        draft_state.selected_issue_id = std::nullopt;
    }
}

void WorkController::clear_messages() {
    std::lock_guard<std::mutex> lock(mutex_);
    status_message_ = std::nullopt;
    error_message_ = std::nullopt;
}

bool WorkController::has_pending_autosave(const std::string& project_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto draft_entry = drafts_by_project_.find(project_id);
    if (draft_entry == drafts_by_project_.end() || !draft_entry->second.initialized) {
        return false;
    }
    return draft_entry->second.dirty && draft_entry->second.autosave_pending;
}

bool WorkController::tick_autosave(const Project& project, std::int64_t now_ms) {
    if (project.id.empty()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (saving_) {
            return false;
        }
        const auto draft_entry = drafts_by_project_.find(project.id);
        if (draft_entry == drafts_by_project_.end() || !draft_entry->second.initialized) {
            return false;
        }
        const ProjectDraftState& draft_state = draft_entry->second;
        if (!draft_state.dirty || !draft_state.autosave_pending) {
            return false;
        }
        if (now_ms - draft_state.last_edit_ms < kWorkDraftConfig.autosave_delay_ms) {
            return false;
        }
    }
    return save_draft_impl(project, false, nullptr, nullptr);
}

bool WorkController::tick_autosave_async(
    const Project& project,
    std::int64_t now_ms,
    SaveDraftCallback on_complete) {
    if (project.id.empty()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (saving_) {
            return false;
        }
        const auto draft_entry = drafts_by_project_.find(project.id);
        if (draft_entry == drafts_by_project_.end() || !draft_entry->second.initialized) {
            return false;
        }
        const ProjectDraftState& draft_state = draft_entry->second;
        if (!draft_state.dirty || !draft_state.autosave_pending) {
            return false;
        }
        if (now_ms - draft_state.last_edit_ms < kWorkDraftConfig.autosave_delay_ms) {
            return false;
        }
    }
    save_draft_async(project, std::move(on_complete));
    return true;
}

bool WorkController::flush_autosave(const Project& project) {
    if (project.id.empty()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto draft_entry = drafts_by_project_.find(project.id);
        if (draft_entry == drafts_by_project_.end() || !draft_entry->second.initialized ||
            (!draft_entry->second.dirty && !draft_entry->second.autosave_pending)) {
            return true;
        }
    }
    return save_draft_impl(project, false, nullptr, nullptr);
}

bool WorkController::export_plain_text(
    const Project& project,
    const std::optional<std::string>& explicit_directory) {
    if (project.id.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = "Select a project before exporting a draft.";
        return false;
    }

    std::string draft_text;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ProjectDraftState& draft_state = ensure_initialized_locked(project);
        draft_text = draft_state.text;
        if (count_words(draft_text) == 0) {
            error_message_ = "Write some text in your draft before exporting.";
            status_message_ = std::nullopt;
            return false;
        }
    }

    namespace fs = std::filesystem;
    fs::path target_directory;
    if (explicit_directory.has_value() && !explicit_directory->empty()) {
        target_directory = fs::path(*explicit_directory);
    } else if (project.path.has_value() && !project.path->empty()) {
        target_directory = fs::path(*project.path);
    } else {
        const char* home_env = std::getenv("HOME");
        if (home_env != nullptr && *home_env != '\0') {
            const fs::path downloads_dir = fs::path(home_env) / "Downloads";
            std::error_code check_error;
            if (fs::is_directory(downloads_dir, check_error)) {
                target_directory = downloads_dir;
            } else {
                target_directory = fs::path(home_env);
            }
        } else {
            std::error_code cwd_error;
            target_directory = fs::current_path(cwd_error);
        }
    }

    std::error_code dir_error;
    fs::create_directories(target_directory, dir_error);
    if (dir_error) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = "Failed to create export directory: " + dir_error.message();
        status_message_ = std::nullopt;
        return false;
    }

    const fs::path output_path = target_directory / build_export_filename(project);
    std::ofstream output_file(output_path, std::ios::binary | std::ios::trunc);
    if (!output_file.is_open()) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = "Failed to open export file: " + output_path.string();
        status_message_ = std::nullopt;
        return false;
    }

    output_file.write(draft_text.data(), static_cast<std::streamsize>(draft_text.size()));
    output_file.close();
    if (!output_file) {
        std::lock_guard<std::mutex> lock(mutex_);
        error_message_ = "Failed to write export file: " + output_path.string();
        status_message_ = std::nullopt;
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    status_message_ = "Exported draft to " + output_path.string();
    error_message_ = std::nullopt;
    return true;
}

bool WorkController::save_draft_impl(
    const Project& project,
    bool already_marked_saving,
    nlohmann::json* saved_document_out,
    std::string* updated_at_out) {
    if (project.id.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (already_marked_saving) {
            saving_ = false;
        }
        error_message_ = "Select a project before saving a draft.";
        return false;
    }

    if (!api_client_) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (already_marked_saving) {
            saving_ = false;
        }
        error_message_ = "API client is not configured.";
        return false;
    }

    std::string plain_text_snapshot;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ProjectDraftState& draft_state = ensure_initialized_locked(project);
        plain_text_snapshot = draft_state.text;
        saving_ = true;
        error_message_ = std::nullopt;
        status_message_ = std::nullopt;
    }

    const nlohmann::json prosemirror_document = build_prosemirror_doc(plain_text_snapshot);
    const std::optional<nlohmann::json> draft_payload(std::in_place, prosemirror_document);
    const ApiResult<std::string> save_result =
        api_client_->save_draft(project.id, draft_payload);

    std::lock_guard<std::mutex> lock(mutex_);
    saving_ = false;
    if (!save_result.ok()) {
        error_message_ = save_result.error.has_value() ? save_result.error->message
                                                       : "Failed to save draft.";
        return false;
    }

    ProjectDraftState& draft_state = ensure_initialized_locked(project);
    if (draft_state.text == plain_text_snapshot) {
        draft_state.dirty = false;
        draft_state.autosave_pending = false;
    }

    const std::string saved_timestamp =
        (save_result.value.has_value() && !save_result.value->empty())
            ? *save_result.value
            : TextUtils::current_iso_utc_timestamp();
    draft_state.last_saved_at = saved_timestamp;
    status_message_ = "Draft saved.";
    error_message_ = std::nullopt;

    if (saved_document_out != nullptr) {
        *saved_document_out = prosemirror_document;
    }
    if (updated_at_out != nullptr) {
        *updated_at_out = saved_timestamp;
    }
    return true;
}

bool WorkController::save_draft(const Project& project) {
    return save_draft_impl(project, false, nullptr, nullptr);
}

bool WorkController::run_proofread_impl(
    const Project& project,
    std::int64_t connection_id,
    const std::string& provider,
    const std::string& model,
    bool already_marked_reviewing) {
    if (project.id.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (already_marked_reviewing) {
            reviewing_ = false;
        }
        error_message_ = "Select a project before proofreading.";
        return false;
    }

    if (!api_client_) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (already_marked_reviewing) {
            reviewing_ = false;
        }
        error_message_ = "API client is not configured.";
        return false;
    }

    std::string draft_text;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ProjectDraftState& draft_state = ensure_initialized_locked(project);
        draft_text = draft_state.text;

        if (count_words(draft_text) == 0) {
            if (already_marked_reviewing) {
                reviewing_ = false;
            }
            error_message_ = "Write some text in your draft before proofreading.";
            return false;
        }

        if (connection_id <= 0 || provider.empty() || model.empty()) {
            if (already_marked_reviewing) {
                reviewing_ = false;
            }
            error_message_ = "Connect a provider and select a model before proofreading.";
            return false;
        }

        reviewing_ = true;
        error_message_ = std::nullopt;
        status_message_ = std::nullopt;
    }

    ProofreadRequest proofread_request;
    proofread_request.project_id = project.id;
    proofread_request.connection_id = connection_id;
    proofread_request.provider = provider;
    proofread_request.model = model;
    proofread_request.text = draft_text;

    const ApiResult<ProofreadResult> proofread_result =
        api_client_->proofread_draft(proofread_request);

    std::lock_guard<std::mutex> lock(mutex_);
    reviewing_ = false;
    if (!proofread_result.ok()) {
        error_message_ = proofread_result.error.has_value() ? proofread_result.error->message
                                                            : "Proofreading request failed.";
        return false;
    }

    ProjectDraftState& draft_state = ensure_initialized_locked(project);
    draft_state.issues = proofread_result.value->issues;
    draft_state.topic = proofread_result.value->topic;
    draft_state.essay_file = proofread_result.value->essay_file;
    draft_state.essay_truncated = proofread_result.value->essay_truncated;
    draft_state.has_reviewed = true;
    draft_state.selected_issue_id = std::nullopt;

    if (draft_state.issues.empty()) {
        status_message_ = "Proofread complete — no issues found.";
    } else {
        const std::size_t issue_count = draft_state.issues.size();
        status_message_ = "Proofread complete — " + std::to_string(issue_count) +
                          (issue_count == 1 ? " issue found." : " issues found.");
    }
    error_message_ = std::nullopt;
    return true;
}

bool WorkController::run_proofread(
    const Project& project,
    std::int64_t connection_id,
    const std::string& provider,
    const std::string& model) {
    return run_proofread_impl(project, connection_id, provider, model, false);
}

void WorkController::save_draft_async(const Project& project, SaveDraftCallback on_complete) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (saving_) {
            return;
        }
        saving_ = true;
        error_message_ = std::nullopt;
        status_message_ = std::nullopt;
    }

    std::lock_guard<std::mutex> worker_lock(worker_lifecycle_mutex_);
    if (save_worker_.joinable()) {
        save_worker_.join();
    }

    save_worker_ = std::thread(
        [this, project_copy = project, callback = std::move(on_complete)]() {
            nlohmann::json saved_document;
            std::string updated_at;
            const bool saved = save_draft_impl(project_copy, true, &saved_document, &updated_at);
            if (callback) {
                callback(saved, saved_document, updated_at);
            }
        });
}

void WorkController::run_proofread_async(
    const Project& project,
    std::int64_t connection_id,
    std::string provider,
    std::string model,
    ProofreadCallback on_complete) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (reviewing_) {
            return;
        }
        reviewing_ = true;
        error_message_ = std::nullopt;
        status_message_ = std::nullopt;
    }

    std::lock_guard<std::mutex> worker_lock(worker_lifecycle_mutex_);
    if (proofread_worker_.joinable()) {
        proofread_worker_.join();
    }

    proofread_worker_ = std::thread(
        [this,
         project_copy = project,
         connection_id,
         provider_copy = std::move(provider),
         model_copy = std::move(model),
         callback = std::move(on_complete)]() {
            const bool succeeded =
                run_proofread_impl(project_copy, connection_id, provider_copy, model_copy, true);
            if (callback) {
                callback(succeeded);
            }
        });
}

}  // namespace cowriter
