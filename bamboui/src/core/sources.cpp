#include "core/sources.hpp"

namespace cowriter::sources {

std::string document_heading(const ProjectDocument& doc) {
    return doc.title.value_or(doc.filename);
}
std::string document_status_label(const ProjectDocument&) { return "Pending"; }
std::string format_file_size(std::int64_t bytes) { return std::to_string(bytes) + " B"; }
std::vector<ProjectDocument> filter_and_sort(
    const std::vector<ProjectDocument>& docs, const std::string&, SortOrder) {
    return docs;
}

}  // namespace cowriter::sources
