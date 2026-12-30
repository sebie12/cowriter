#include "core/sources.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <string_view>

namespace cowriter::sources {

namespace {

std::string trim_whitespace(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
        text.remove_suffix(1);
    }
    return std::string(text);
}

std::string to_lower_ascii(std::string_view text) {
    std::string lowercase_text;
    lowercase_text.reserve(text.size());
    for (unsigned char character : text) {
        lowercase_text.push_back(static_cast<char>(std::tolower(character)));
    }
    return lowercase_text;
}

bool contains_case_insensitive(std::string_view text, std::string_view lowercase_query) {
    return to_lower_ascii(text).find(lowercase_query) != std::string::npos;
}

std::string sort_name_key(const ProjectDocument& document) {
    if (document.title.has_value()) {
        const std::string trimmed_title = trim_whitespace(*document.title);
        if (!trimmed_title.empty()) {
            return to_lower_ascii(trimmed_title);
        }
    }
    return to_lower_ascii(document.filename);
}

int status_sort_rank(DocumentIndexStatus status) {
    // Surface actionable documents first: Failed -> Extracting -> Pending -> Ready.
    switch (status) {
        case DocumentIndexStatus::Failed: return 0;
        case DocumentIndexStatus::Extracting: return 1;
        case DocumentIndexStatus::Pending: return 2;
        case DocumentIndexStatus::Ready: return 3;
    }
    return 4;
}

}  // namespace

std::string surname(const std::string& author) {
    const std::string trimmed_author = trim_whitespace(author);
    if (trimmed_author.empty()) {
        return {};
    }
    if (const auto comma_index = trimmed_author.find(','); comma_index != std::string::npos) {
        return trim_whitespace(std::string_view(trimmed_author).substr(0, comma_index));
    }
    std::size_t surname_start_index = trimmed_author.size();
    while (surname_start_index > 0 &&
           !std::isspace(static_cast<unsigned char>(trimmed_author[surname_start_index - 1]))) {
        --surname_start_index;
    }
    return trimmed_author.substr(surname_start_index);
}

std::optional<std::string> authors_short(const std::vector<std::string>& authors) {
    std::vector<std::string> surnames;
    surnames.reserve(authors.size());
    for (const auto& author : authors) {
        const std::string author_surname = surname(author);
        if (!author_surname.empty()) {
            surnames.push_back(author_surname);
        }
    }
    if (surnames.empty()) {
        return std::nullopt;
    }
    if (surnames.size() == 1) {
        return surnames[0];
    }
    if (surnames.size() == 2) {
        return surnames[0] + " & " + surnames[1];
    }
    return surnames[0] + " et al.";
}

bool is_flattened(const ProjectDocument& document) {
    return document.index_status == DocumentIndexStatus::Ready && document.extension == "pdf" &&
           document.extraction.has_value() &&
           (*document.extraction == "layout" || *document.extraction == "text-layer");
}

bool is_indexing(const ProjectDocument& document) {
    return document.index_status == DocumentIndexStatus::Pending ||
           document.index_status == DocumentIndexStatus::Extracting;
}

bool has_accepted_extension(const std::string& filename) {
    constexpr std::array<std::string_view, 5> kAcceptedExtensions = {
        ".pdf", ".docx", ".tex", ".txt", ".md"};
    const std::string lowercase_filename = to_lower_ascii(filename);
    for (const auto accepted_extension : kAcceptedExtensions) {
        if (lowercase_filename.size() >= accepted_extension.size() &&
            lowercase_filename.compare(lowercase_filename.size() - accepted_extension.size(),
                                       accepted_extension.size(), accepted_extension) == 0) {
            return true;
        }
    }
    return false;
}

std::string document_heading(const ProjectDocument& document) {
    const std::string title =
        document.title.has_value() ? trim_whitespace(*document.title) : std::string{};
    const auto formatted_authors = authors_short(document.authors);

    if (!title.empty()) {
        if (formatted_authors.has_value()) {
            if (document.year.has_value()) {
                return title + " \xE2\x80\x94 " + *formatted_authors + " (" +
                       std::to_string(*document.year) + ")";
            }
            return title + " \xE2\x80\x94 " + *formatted_authors;
        }
        if (document.year.has_value()) {
            return title + " (" + std::to_string(*document.year) + ")";
        }
        return title;
    }

    if (formatted_authors.has_value()) {
        if (document.year.has_value()) {
            return *formatted_authors + " (" + std::to_string(*document.year) + ")";
        }
        return *formatted_authors;
    }

    return document.filename;
}

std::string document_status_label(const ProjectDocument& document) {
    switch (document.index_status) {
        case DocumentIndexStatus::Pending:
            return "Queued";
        case DocumentIndexStatus::Extracting:
            if (document.page_count.has_value() && *document.page_count > 0) {
                const std::int64_t completed_pages = std::max<std::int64_t>(0, document.pages_done);
                const std::int64_t current_page =
                    std::min(completed_pages + 1, *document.page_count);
                return "Reading p. " + std::to_string(current_page) + " of " +
                       std::to_string(*document.page_count);
            }
            return "Reading\xE2\x80\xA6";
        case DocumentIndexStatus::Ready:
            if (is_flattened(document)) {
                return "Ready, tables flattened";
            }
            return "Ready";
        case DocumentIndexStatus::Failed:
            return "Couldn't be read";
    }
    return "Queued";
}

std::string format_file_size(std::int64_t bytes) {
    if (bytes <= 0) {
        return "0 B";
    }
    if (bytes < 1024) {
        return std::to_string(bytes) + " B";
    }

    constexpr std::array<const char*, 3> kSizeUnits = {"KB", "MB", "GB"};
    double scaled_size = static_cast<double>(bytes) / 1024.0;
    std::size_t unit_index = 0;
    while (scaled_size >= 1024.0 && unit_index + 1 < kSizeUnits.size()) {
        scaled_size /= 1024.0;
        ++unit_index;
    }

    if (scaled_size < 10.0) {
        std::ostringstream formatted_stream;
        formatted_stream << std::fixed << std::setprecision(1) << scaled_size << ' '
                         << kSizeUnits[unit_index];
        return formatted_stream.str();
    }
    return std::to_string(static_cast<std::int64_t>(std::llround(scaled_size))) + " " +
           kSizeUnits[unit_index];
}

std::vector<ProjectDocument> filter_and_sort(
    const std::vector<ProjectDocument>& documents,
    const std::string& query,
    SortOrder sort_order) {
    const std::string lowercase_query = to_lower_ascii(trim_whitespace(query));
    std::vector<ProjectDocument> matching_documents;
    matching_documents.reserve(documents.size());

    for (const auto& document : documents) {
        if (lowercase_query.empty()) {
            matching_documents.push_back(document);
            continue;
        }

        bool matches_query = contains_case_insensitive(document.filename, lowercase_query);
        if (!matches_query && document.title.has_value()) {
            matches_query = contains_case_insensitive(*document.title, lowercase_query);
        }
        if (!matches_query && !document.authors.empty()) {
            std::string joined_authors;
            for (std::size_t author_index = 0; author_index < document.authors.size();
                 ++author_index) {
                if (author_index > 0) {
                    joined_authors.push_back(' ');
                }
                joined_authors += document.authors[author_index];
            }
            matches_query = contains_case_insensitive(joined_authors, lowercase_query);
        }
        if (!matches_query && document.year.has_value()) {
            matches_query =
                contains_case_insensitive(std::to_string(*document.year), lowercase_query);
        }

        if (matches_query) {
            matching_documents.push_back(document);
        }
    }

    std::sort(matching_documents.begin(), matching_documents.end(),
              [sort_order](const ProjectDocument& left_document,
                           const ProjectDocument& right_document) {
                  switch (sort_order) {
                      case SortOrder::NewestFirst:
                          if (left_document.created_at != right_document.created_at) {
                              return left_document.created_at > right_document.created_at;
                          }
                          return left_document.id > right_document.id;
                      case SortOrder::NameAsc: {
                          const std::string left_sort_key = sort_name_key(left_document);
                          const std::string right_sort_key = sort_name_key(right_document);
                          if (left_sort_key != right_sort_key) {
                              return left_sort_key < right_sort_key;
                          }
                          return left_document.id < right_document.id;
                      }
                      case SortOrder::Status: {
                          const int left_status_rank = status_sort_rank(left_document.index_status);
                          const int right_status_rank =
                              status_sort_rank(right_document.index_status);
                          if (left_status_rank != right_status_rank) {
                              return left_status_rank < right_status_rank;
                          }
                          const std::string left_sort_key = sort_name_key(left_document);
                          const std::string right_sort_key = sort_name_key(right_document);
                          if (left_sort_key != right_sort_key) {
                              return left_sort_key < right_sort_key;
                          }
                          return left_document.id < right_document.id;
                      }
                  }
                  return left_document.id < right_document.id;
              });

    return matching_documents;
}

}  // namespace cowriter::sources
