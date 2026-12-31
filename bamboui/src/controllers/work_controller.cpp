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

struct InlineFormatSpec {
    std::string_view marker;
    std::string_view placeholder;
};

InlineFormatSpec inline_format_spec(DraftInlineFormat format) {
    switch (format) {
        case DraftInlineFormat::Bold:
            return InlineFormatSpec{"**", "bold"};
        case DraftInlineFormat::Italic:
            return InlineFormatSpec{"*", "italic"};
        case DraftInlineFormat::Strike:
            return InlineFormatSpec{"~~", "strikethrough"};
    }
    return InlineFormatSpec{"**", "bold"};
}

std::string_view line_format_prefix(DraftLineFormat format) {
    switch (format) {
        case DraftLineFormat::Heading1:
            return "# ";
        case DraftLineFormat::Heading2:
            return "## ";
        case DraftLineFormat::Heading3:
            return "### ";
        case DraftLineFormat::BulletList:
            return "- ";
        case DraftLineFormat::OrderedList:
            return "1. ";
        case DraftLineFormat::Blockquote:
            return "> ";
    }
    return "";
}

std::size_t count_leading_char(std::string_view text, char target_char) {
    std::size_t count = 0;
    while (count < text.size() && text[count] == target_char) {
        ++count;
    }
    return count;
}

std::size_t count_trailing_char(std::string_view text, char target_char) {
    std::size_t count = 0;
    while (count < text.size() && text[text.size() - 1 - count] == target_char) {
        ++count;
    }
    return count;
}

bool is_slice_wrapped_by_marker(std::string_view slice, std::string_view marker) {
    if (slice.size() < marker.size() * 2) {
        return false;
    }
    if (!slice.starts_with(marker) || !slice.ends_with(marker)) {
        return false;
    }
    if (marker == "*") {
        const std::size_t leading_stars = count_leading_char(slice, '*');
        const std::size_t trailing_stars = count_trailing_char(slice, '*');
        return (leading_stars % 2 == 1) && (trailing_stars % 2 == 1);
    }
    return true;
}

bool is_selection_surrounded_by_marker(
    std::string_view text,
    std::size_t start,
    std::size_t end,
    std::string_view marker) {
    if (start < marker.size() || end + marker.size() > text.size()) {
        return false;
    }
    const std::string_view before_slice = text.substr(start - marker.size(), marker.size());
    const std::string_view after_slice = text.substr(end, marker.size());
    if (before_slice != marker || after_slice != marker) {
        return false;
    }
    if (marker == "*") {
        const std::size_t leading_stars = count_trailing_char(text.substr(0, start), '*');
        const std::size_t trailing_stars = count_leading_char(text.substr(end), '*');
        return (leading_stars % 2 == 1) && (trailing_stars % 2 == 1);
    }
    return true;
}

std::optional<std::size_t> match_heading_prefix_length(std::string_view line, int* level_out = nullptr) {
    std::size_t hash_count = 0;
    while (hash_count < line.size() && line[hash_count] == '#' && hash_count < 6) {
        ++hash_count;
    }
    if (hash_count >= 1 && hash_count < line.size() && line[hash_count] == ' ') {
        if (level_out != nullptr) {
            *level_out = static_cast<int>(hash_count);
        }
        return hash_count + 1;
    }
    return std::nullopt;
}

std::optional<std::size_t> match_bullet_prefix_length(std::string_view line) {
    if (line.size() >= 2 && (line[0] == '-' || line[0] == '*') && line[1] == ' ') {
        return 2;
    }
    return std::nullopt;
}

std::optional<std::size_t> match_ordered_list_prefix_length(std::string_view line) {
    std::size_t digit_count = 0;
    while (digit_count < line.size() &&
           std::isdigit(static_cast<unsigned char>(line[digit_count])) != 0) {
        ++digit_count;
    }
    if (digit_count >= 1 && digit_count + 1 < line.size() && line[digit_count] == '.' &&
        line[digit_count + 1] == ' ') {
        return digit_count + 2;
    }
    return std::nullopt;
}

std::optional<std::size_t> match_blockquote_prefix_length(std::string_view line) {
    if (line.size() >= 2 && line[0] == '>' && line[1] == ' ') {
        return 2;
    }
    if (line == ">") {
        return 1;
    }
    return std::nullopt;
}

std::size_t matching_line_prefix_length(std::string_view line, DraftLineFormat format) {
    switch (format) {
        case DraftLineFormat::Heading1:
            return line.starts_with("# ") ? 2 : 0;
        case DraftLineFormat::Heading2:
            return line.starts_with("## ") ? 3 : 0;
        case DraftLineFormat::Heading3:
            return line.starts_with("### ") ? 4 : 0;
        case DraftLineFormat::BulletList:
            return match_bullet_prefix_length(line).value_or(0);
        case DraftLineFormat::OrderedList:
            return match_ordered_list_prefix_length(line).value_or(0);
        case DraftLineFormat::Blockquote:
            return match_blockquote_prefix_length(line).value_or(0);
    }
    return 0;
}

std::string_view strip_any_known_line_prefix(std::string_view line) {
    if (const auto heading_length = match_heading_prefix_length(line)) {
        return line.substr(*heading_length);
    }
    if (const auto bullet_length = match_bullet_prefix_length(line)) {
        return line.substr(*bullet_length);
    }
    if (const auto ordered_length = match_ordered_list_prefix_length(line)) {
        return line.substr(*ordered_length);
    }
    if (const auto quote_length = match_blockquote_prefix_length(line)) {
        return line.substr(*quote_length);
    }
    return line;
}

std::vector<std::string_view> split_lines_view(std::string_view text) {
    std::vector<std::string_view> lines;
    std::size_t line_start = 0;
    while (line_start <= text.size()) {
        const std::size_t newline_offset = text.find('\n', line_start);
        if (newline_offset == std::string_view::npos) {
            lines.push_back(text.substr(line_start));
            break;
        }
        lines.push_back(text.substr(line_start, newline_offset - line_start));
        line_start = newline_offset + 1;
    }
    return lines;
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

    if (node_type == "heading") {
        int heading_level = 1;
        const auto attrs_entry = node_json.find("attrs");
        if (attrs_entry != node_json.end() && attrs_entry->is_object()) {
            const auto level_entry = attrs_entry->find("level");
            if (level_entry != attrs_entry->end() && level_entry->is_number_integer()) {
                heading_level = std::clamp(level_entry->get<int>(), 1, 6);
            }
        }
        std::string block_text(static_cast<std::size_t>(heading_level), '#');
        block_text.push_back(' ');
        const auto content_entry = node_json.find("content");
        if (content_entry != node_json.end() && content_entry->is_array()) {
            for (const auto& inline_node : *content_entry) {
                collect_inline_text(inline_node, block_text);
            }
        }
        extracted_blocks.push_back(std::move(block_text));
        return;
    }

    if (node_type == "blockquote") {
        std::vector<std::string> inner_blocks;
        const auto content_entry = node_json.find("content");
        if (content_entry != node_json.end() && content_entry->is_array()) {
            for (const auto& child_node : *content_entry) {
                collect_prosemirror_blocks(child_node, inner_blocks);
            }
        }
        if (!inner_blocks.empty()) {
            std::string quoted_block;
            for (std::size_t block_index = 0; block_index < inner_blocks.size(); ++block_index) {
                if (block_index > 0) {
                    quoted_block += "\n> \n";
                }
                const auto lines = split_lines_view(inner_blocks[block_index]);
                for (std::size_t line_index = 0; line_index < lines.size(); ++line_index) {
                    if (line_index > 0) {
                        quoted_block.push_back('\n');
                    }
                    quoted_block += "> ";
                    quoted_block += lines[line_index];
                }
            }
            extracted_blocks.push_back(std::move(quoted_block));
        }
        return;
    }

    if (node_type == "bulletList" || node_type == "orderedList") {
        const bool is_ordered = (node_type == "orderedList");
        std::string list_block;
        std::size_t item_number = 1;
        const auto content_entry = node_json.find("content");
        if (content_entry != node_json.end() && content_entry->is_array()) {
            for (const auto& list_item_node : *content_entry) {
                std::vector<std::string> item_blocks;
                collect_prosemirror_blocks(list_item_node, item_blocks);
                if (item_blocks.empty()) {
                    continue;
                }
                if (!list_block.empty()) {
                    list_block.push_back('\n');
                }
                const std::string item_prefix =
                    is_ordered ? (std::to_string(item_number) + ". ") : std::string("- ");
                list_block += item_prefix;
                for (std::size_t sub_index = 0; sub_index < item_blocks.size(); ++sub_index) {
                    if (sub_index > 0) {
                        list_block.push_back('\n');
                    }
                    list_block += item_blocks[sub_index];
                }
                ++item_number;
            }
        }
        if (!list_block.empty()) {
            extracted_blocks.push_back(std::move(list_block));
        }
        return;
    }

    if (node_type == "paragraph" || node_type == "codeBlock") {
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

    // Container nodes: doc, listItem, or unknown wrappers.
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

nlohmann::json build_inline_content_array(std::string_view block_text) {
    nlohmann::json inline_nodes = nlohmann::json::array();
    std::size_t segment_start = 0;
    while (segment_start <= block_text.size()) {
        const std::size_t newline_offset = block_text.find('\n', segment_start);
        const bool has_newline = (newline_offset != std::string_view::npos);
        const std::size_t segment_end = has_newline ? newline_offset : block_text.size();

        if (segment_end > segment_start) {
            inline_nodes.push_back({
                {"type", "text"},
                {"text", std::string(block_text.substr(segment_start, segment_end - segment_start))},
            });
        }
        if (has_newline) {
            inline_nodes.push_back({{"type", "hardBreak"}});
            segment_start = newline_offset + 1;
        } else {
            break;
        }
    }
    return inline_nodes;
}

nlohmann::json build_paragraph_node(std::string_view paragraph_text) {
    nlohmann::json paragraph_node = {{"type", "paragraph"}};
    if (paragraph_text.empty()) {
        return paragraph_node;
    }

    nlohmann::json inline_nodes = build_inline_content_array(paragraph_text);
    if (!inline_nodes.empty()) {
        paragraph_node["content"] = std::move(inline_nodes);
    }
    return paragraph_node;
}

nlohmann::json build_block_node(std::string_view block_text) {
    if (block_text.empty()) {
        return nlohmann::json{{"type", "paragraph"}};
    }

    const auto lines = split_lines_view(block_text);

    // Single-line heading (# / ## / ### ...)
    if (lines.size() == 1) {
        int heading_level = 0;
        if (const auto prefix_length = match_heading_prefix_length(lines[0], &heading_level)) {
            nlohmann::json heading_node = {
                {"type", "heading"},
                {"attrs", {{"level", std::clamp(heading_level, 1, 6)}}},
            };
            const std::string_view heading_body = lines[0].substr(*prefix_length);
            if (!heading_body.empty()) {
                heading_node["content"] = build_inline_content_array(heading_body);
            }
            return heading_node;
        }
    }

    // Blockquote: every non-empty line starts with "> " or ">"
    bool all_lines_quoted = !lines.empty();
    for (std::string_view line : lines) {
        if (!match_blockquote_prefix_length(line).has_value()) {
            all_lines_quoted = false;
            break;
        }
    }
    if (all_lines_quoted) {
        std::string quoted_text;
        for (std::size_t line_index = 0; line_index < lines.size(); ++line_index) {
            if (line_index > 0) {
                quoted_text.push_back('\n');
            }
            const std::size_t prefix_length = match_blockquote_prefix_length(lines[line_index]).value_or(0);
            quoted_text += lines[line_index].substr(prefix_length);
        }
        return nlohmann::json{
            {"type", "blockquote"},
            {"content", nlohmann::json::array({build_paragraph_node(quoted_text)})},
        };
    }

    // Bullet list: every non-empty line starts with "- " or "* "
    bool all_lines_bullet = !lines.empty();
    for (std::string_view line : lines) {
        if (!match_bullet_prefix_length(line).has_value()) {
            all_lines_bullet = false;
            break;
        }
    }
    if (all_lines_bullet) {
        nlohmann::json list_items = nlohmann::json::array();
        for (std::string_view line : lines) {
            const std::size_t prefix_length = match_bullet_prefix_length(line).value_or(0);
            list_items.push_back({
                {"type", "listItem"},
                {"content", nlohmann::json::array({build_paragraph_node(line.substr(prefix_length))})},
            });
        }
        return nlohmann::json{{"type", "bulletList"}, {"content", std::move(list_items)}};
    }

    // Ordered list: every non-empty line starts with "<digits>. "
    bool all_lines_ordered = !lines.empty();
    for (std::string_view line : lines) {
        if (!match_ordered_list_prefix_length(line).has_value()) {
            all_lines_ordered = false;
            break;
        }
    }
    if (all_lines_ordered) {
        nlohmann::json list_items = nlohmann::json::array();
        for (std::string_view line : lines) {
            const std::size_t prefix_length = match_ordered_list_prefix_length(line).value_or(0);
            list_items.push_back({
                {"type", "listItem"},
                {"content", nlohmann::json::array({build_paragraph_node(line.substr(prefix_length))})},
            });
        }
        return nlohmann::json{{"type", "orderedList"}, {"content", std::move(list_items)}};
    }

    return build_paragraph_node(block_text);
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
        const std::string_view block_text =
            remaining_view.substr(block_start, block_end - block_start);
        content_nodes.push_back(build_block_node(block_text));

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

std::string WorkController::wrap_inline_format(
    const std::string& draft_text,
    std::size_t selection_start,
    std::size_t selection_end,
    DraftInlineFormat format) {
    const InlineFormatSpec format_spec = inline_format_spec(format);
    const std::size_t clamped_start = std::min(selection_start, draft_text.size());
    const std::size_t clamped_end = std::min(selection_end, draft_text.size());
    const std::size_t range_start = std::min(clamped_start, clamped_end);
    const std::size_t range_end = std::max(clamped_start, clamped_end);

    if (range_start == range_end) {
        std::string updated_text = draft_text;
        std::string inserted;
        inserted.reserve(format_spec.marker.size() * 2 + format_spec.placeholder.size());
        inserted += format_spec.marker;
        inserted += format_spec.placeholder;
        inserted += format_spec.marker;
        updated_text.insert(range_start, inserted);
        return updated_text;
    }

    const std::string_view selected_slice(draft_text.data() + range_start, range_end - range_start);
    if (is_slice_wrapped_by_marker(selected_slice, format_spec.marker)) {
        std::string updated_text = draft_text;
        const std::string_view inner_slice =
            selected_slice.substr(format_spec.marker.size(), selected_slice.size() - format_spec.marker.size() * 2);
        updated_text.replace(range_start, range_end - range_start, inner_slice);
        return updated_text;
    }

    if (is_selection_surrounded_by_marker(draft_text, range_start, range_end, format_spec.marker)) {
        std::string updated_text = draft_text;
        updated_text.erase(range_end, format_spec.marker.size());
        updated_text.erase(range_start - format_spec.marker.size(), format_spec.marker.size());
        return updated_text;
    }

    std::string updated_text = draft_text;
    std::string wrapped;
    wrapped.reserve(format_spec.marker.size() * 2 + selected_slice.size());
    wrapped += format_spec.marker;
    wrapped += selected_slice;
    wrapped += format_spec.marker;
    updated_text.replace(range_start, range_end - range_start, wrapped);
    return updated_text;
}

std::string WorkController::toggle_line_prefix_in_text(
    const std::string& draft_text,
    std::size_t selection_start,
    std::size_t selection_end,
    DraftLineFormat format) {
    const std::size_t clamped_start = std::min(selection_start, draft_text.size());
    const std::size_t clamped_end = std::min(selection_end, draft_text.size());
    const std::size_t range_start = std::min(clamped_start, clamped_end);
    std::size_t range_end = std::max(clamped_start, clamped_end);

    if (draft_text.empty()) {
        return std::string(line_format_prefix(format));
    }

    if (range_end > range_start && draft_text[range_end - 1] == '\n') {
        --range_end;
    }

    const std::size_t preceding_newline = draft_text.rfind('\n', range_start == 0 ? 0 : range_start - 1);
    const std::size_t block_start =
        (range_start == 0 || preceding_newline == std::string::npos) ? 0 : preceding_newline + 1;
    const std::size_t following_newline = draft_text.find('\n', range_end);
    const std::size_t block_end =
        (following_newline == std::string::npos) ? draft_text.size() : following_newline;

    const std::string_view block_slice(draft_text.data() + block_start, block_end - block_start);
    const std::vector<std::string_view> lines = split_lines_view(block_slice);

    bool has_non_empty_line = false;
    bool all_lines_have_prefix = true;
    for (std::string_view line : lines) {
        if (lines.size() > 1 && line.empty()) {
            continue;
        }
        has_non_empty_line = true;
        if (matching_line_prefix_length(line, format) == 0) {
            all_lines_have_prefix = false;
            break;
        }
    }

    const bool should_remove = has_non_empty_line && all_lines_have_prefix;
    const std::string_view target_prefix = line_format_prefix(format);
    std::string replacement_block;
    replacement_block.reserve(block_slice.size() + lines.size() * 4);

    std::size_t ordered_number = 1;
    for (std::size_t line_index = 0; line_index < lines.size(); ++line_index) {
        if (line_index > 0) {
            replacement_block.push_back('\n');
        }
        const std::string_view line = lines[line_index];
        if (lines.size() > 1 && line.empty()) {
            continue;
        }
        if (should_remove) {
            const std::size_t prefix_length = matching_line_prefix_length(line, format);
            replacement_block += line.substr(prefix_length);
        } else {
            const std::string_view stripped_line = strip_any_known_line_prefix(line);
            if (format == DraftLineFormat::OrderedList) {
                replacement_block += std::to_string(ordered_number);
                replacement_block += ". ";
                ++ordered_number;
            } else {
                replacement_block += target_prefix;
            }
            replacement_block += stripped_line;
        }
    }

    std::string updated_text = draft_text;
    updated_text.replace(block_start, block_end - block_start, replacement_block);
    return updated_text;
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

bool WorkController::insert_or_wrap_format(
    const Project& project,
    DraftInlineFormat format,
    std::optional<std::size_t> selection_start,
    std::optional<std::size_t> selection_end) {
    if (project.id.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ProjectDraftState& draft_state = ensure_initialized_locked(project);
    const std::string previous_text = draft_state.text;

    std::string updated_text;
    if (selection_start.has_value() && selection_end.has_value()) {
        updated_text = wrap_inline_format(previous_text, *selection_start, *selection_end, format);
    } else {
        std::string insertion_base = previous_text;
        if (!insertion_base.empty() && !TextUtils::is_ascii_whitespace(insertion_base.back())) {
            insertion_base.push_back(' ');
        }
        updated_text = wrap_inline_format(
            insertion_base, insertion_base.size(), insertion_base.size(), format);
    }

    if (updated_text == previous_text) {
        return false;
    }

    const TextDiffSpan diff_span = compute_text_diff(previous_text, updated_text);
    push_undo_snapshot(draft_state.undo_stack, previous_text);
    draft_state.redo_stack.clear();
    draft_state.text = std::move(updated_text);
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

bool WorkController::toggle_line_prefix(
    const Project& project,
    DraftLineFormat format,
    std::optional<std::size_t> selection_start,
    std::optional<std::size_t> selection_end) {
    if (project.id.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ProjectDraftState& draft_state = ensure_initialized_locked(project);
    const std::string previous_text = draft_state.text;

    const std::size_t start_offset = selection_start.value_or(previous_text.size());
    const std::size_t end_offset = selection_end.value_or(start_offset);
    std::string updated_text =
        toggle_line_prefix_in_text(previous_text, start_offset, end_offset, format);

    if (updated_text == previous_text) {
        return false;
    }

    const TextDiffSpan diff_span = compute_text_diff(previous_text, updated_text);
    push_undo_snapshot(draft_state.undo_stack, previous_text);
    draft_state.redo_stack.clear();
    draft_state.text = std::move(updated_text);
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
