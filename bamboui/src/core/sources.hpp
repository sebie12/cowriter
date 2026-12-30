#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/types.hpp"

namespace cowriter::sources {

enum class SortOrder {
    NewestFirst,
    NameAsc,
    Status,
};

std::string document_heading(const ProjectDocument& doc);
std::string document_status_label(const ProjectDocument& doc);
std::string format_file_size(std::int64_t bytes);
std::vector<ProjectDocument> filter_and_sort(
    const std::vector<ProjectDocument>& docs,
    const std::string& query,
    SortOrder order);

}  // namespace cowriter::sources
