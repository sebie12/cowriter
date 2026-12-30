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

std::string trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
        s.remove_suffix(1);
    }
    return std::string(s);
}

std::string to_lower_ascii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char ch : s) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

bool contains_case_insensitive(std::string_view haystack, std::string_view lower_needle) {
    return to_lower_ascii(haystack).find(lower_needle) != std::string::npos;
}

std::string sort_name_key(const ProjectDocument& doc) {
    if (doc.title.has_value()) {
        const std::string t = trim(*doc.title);
        if (!t.empty()) {
            return to_lower_ascii(t);
        }
    }
    return to_lower_ascii(doc.filename);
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
    const std::string trimmed = trim(author);
    if (trimmed.empty()) {
        return {};
    }
    if (const auto comma = trimmed.find(','); comma != std::string::npos) {
        return trim(std::string_view(trimmed).substr(0, comma));
    }
    std::size_t end = trimmed.size();
    std::size_t pos = end;
    while (pos > 0 && !std::isspace(static_cast<unsigned char>(trimmed[pos - 1]))) {
        --pos;
    }
    return trimmed.substr(pos);
}

std::optional<std::string> authors_short(const std::vector<std::string>& authors) {
    std::vector<std::string> cleaned;
    cleaned.reserve(authors.size());
    for (const auto& author : authors) {
        const std::string name = surname(author);
        if (!name.empty()) {
            cleaned.push_back(name);
        }
    }
    if (cleaned.empty()) {
        return std::nullopt;
    }
    if (cleaned.size() == 1) {
        return cleaned[0];
    }
    if (cleaned.size() == 2) {
        return cleaned[0] + " & " + cleaned[1];
    }
    return cleaned[0] + " et al.";
}

bool is_flattened(const ProjectDocument& doc) {
    return doc.index_status == DocumentIndexStatus::Ready && doc.extension == "pdf" &&
           doc.extraction.has_value() &&
           (*doc.extraction == "layout" || *doc.extraction == "text-layer");
}

bool is_indexing(const ProjectDocument& doc) {
    return doc.index_status == DocumentIndexStatus::Pending ||
           doc.index_status == DocumentIndexStatus::Extracting;
}

bool has_accepted_extension(const std::string& filename) {
    constexpr std::array<std::string_view, 5> kAccepted = {".pdf", ".docx", ".tex", ".txt", ".md"};
    const std::string lower = to_lower_ascii(filename);
    for (const auto ext : kAccepted) {
        if (lower.size() >= ext.size() &&
            lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0) {
            return true;
        }
    }
    return false;
}

std::string document_heading(const ProjectDocument& doc) {
    const std::string title = doc.title.has_value() ? trim(*doc.title) : std::string{};
    const auto authors = authors_short(doc.authors);

    if (!title.empty()) {
        if (authors.has_value()) {
            if (doc.year.has_value()) {
                return title + " \xE2\x80\x94 " + *authors + " (" + std::to_string(*doc.year) + ")";
            }
            return title + " \xE2\x80\x94 " + *authors;
        }
        if (doc.year.has_value()) {
            return title + " (" + std::to_string(*doc.year) + ")";
        }
        return title;
    }

    if (authors.has_value()) {
        if (doc.year.has_value()) {
            return *authors + " (" + std::to_string(*doc.year) + ")";
        }
        return *authors;
    }

    return doc.filename;
}

std::string document_status_label(const ProjectDocument& doc) {
    switch (doc.index_status) {
        case DocumentIndexStatus::Pending:
            return "Queued";
        case DocumentIndexStatus::Extracting:
            if (doc.page_count.has_value() && *doc.page_count > 0) {
                const std::int64_t done = std::max<std::int64_t>(0, doc.pages_done);
                const std::int64_t current = std::min(done + 1, *doc.page_count);
                return "Reading p. " + std::to_string(current) + " of " +
                       std::to_string(*doc.page_count);
            }
            return "Reading\xE2\x80\xA6";
        case DocumentIndexStatus::Ready:
            if (is_flattened(doc)) {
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

    constexpr std::array<const char*, 3> kUnits = {"KB", "MB", "GB"};
    double value = static_cast<double>(bytes) / 1024.0;
    std::size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < kUnits.size()) {
        value /= 1024.0;
        ++unit;
    }

    if (value < 10.0) {
        std::ostringstream oss;
        oss << std::fixed << std::setprecision(1) << value << ' ' << kUnits[unit];
        return oss.str();
    }
    return std::to_string(static_cast<std::int64_t>(std::llround(value))) + " " + kUnits[unit];
}

std::vector<ProjectDocument> filter_and_sort(
    const std::vector<ProjectDocument>& docs,
    const std::string& query,
    SortOrder order) {
    const std::string needle = to_lower_ascii(trim(query));
    std::vector<ProjectDocument> filtered;
    filtered.reserve(docs.size());

    for (const auto& doc : docs) {
        if (needle.empty()) {
            filtered.push_back(doc);
            continue;
        }

        bool match = contains_case_insensitive(doc.filename, needle);
        if (!match && doc.title.has_value()) {
            match = contains_case_insensitive(*doc.title, needle);
        }
        if (!match && !doc.authors.empty()) {
            std::string joined_authors;
            for (std::size_t i = 0; i < doc.authors.size(); ++i) {
                if (i > 0) joined_authors.push_back(' ');
                joined_authors += doc.authors[i];
            }
            match = contains_case_insensitive(joined_authors, needle);
        }
        if (!match && doc.year.has_value()) {
            match = contains_case_insensitive(std::to_string(*doc.year), needle);
        }

        if (match) {
            filtered.push_back(doc);
        }
    }

    std::sort(filtered.begin(), filtered.end(), [order](const ProjectDocument& a,
                                                        const ProjectDocument& b) {
        switch (order) {
            case SortOrder::NewestFirst:
                if (a.created_at != b.created_at) {
                    return a.created_at > b.created_at;
                }
                return a.id > b.id;
            case SortOrder::NameAsc: {
                const std::string ka = sort_name_key(a);
                const std::string kb = sort_name_key(b);
                if (ka != kb) {
                    return ka < kb;
                }
                return a.id < b.id;
            }
            case SortOrder::Status: {
                const int ra = status_sort_rank(a.index_status);
                const int rb = status_sort_rank(b.index_status);
                if (ra != rb) {
                    return ra < rb;
                }
                const std::string ka = sort_name_key(a);
                const std::string kb = sort_name_key(b);
                if (ka != kb) {
                    return ka < kb;
                }
                return a.id < b.id;
            }
        }
        return a.id < b.id;
    });

    return filtered;
}

}  // namespace cowriter::sources
