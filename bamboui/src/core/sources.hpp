#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/types.hpp"

namespace cowriter::sources {

enum class SortOrder {
    NewestFirst,
    NameAsc,
    Status,
};

std::string surname(const std::string& author);
std::optional<std::string> authors_short(const std::vector<std::string>& authors);
bool is_flattened(const ProjectDocument& document);
bool is_indexing(const ProjectDocument& document);
bool has_accepted_extension(const std::string& filename);

std::string document_heading(const ProjectDocument& document);
std::string document_status_label(const ProjectDocument& document);
std::string format_file_size(std::int64_t bytes);
std::vector<ProjectDocument> filter_and_sort(
    const std::vector<ProjectDocument>& documents,
    const std::string& query,
    SortOrder sort_order);

}  // namespace cowriter::sources
