#include "core/api_client.hpp"

#include <charconv>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include "core/ndjson.hpp"
#include "core/normalize.hpp"
#include "core/text_utils.hpp"

namespace cowriter {
namespace {

constexpr long kConnectTimeoutSeconds = 5L;

void ensure_curl_global_init() {
    static std::once_flag init_flag;
    std::call_once(init_flag, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

struct CurlHandle {
    CURL* handle = nullptr;
    CurlHandle() {
        ensure_curl_global_init();
        handle = curl_easy_init();
    }
    ~CurlHandle() {
        if (handle) {
            curl_easy_cleanup(handle);
        }
    }
    CurlHandle(const CurlHandle&) = delete;
    CurlHandle& operator=(const CurlHandle&) = delete;
};

struct CurlHeaderList {
    curl_slist* head = nullptr;
    ~CurlHeaderList() {
        if (head) {
            curl_slist_free_all(head);
        }
    }
    void append(const char* header_line) { head = curl_slist_append(head, header_line); }
    CurlHeaderList() = default;
    CurlHeaderList(const CurlHeaderList&) = delete;
    CurlHeaderList& operator=(const CurlHeaderList&) = delete;
};

struct CurlMimeForm {
    curl_mime* form = nullptr;
    explicit CurlMimeForm(CURL* curl_handle)
        : form(curl_handle ? curl_mime_init(curl_handle) : nullptr) {}
    ~CurlMimeForm() {
        if (form) {
            curl_mime_free(form);
        }
    }
    CurlMimeForm(const CurlMimeForm&) = delete;
    CurlMimeForm& operator=(const CurlMimeForm&) = delete;
};

std::string trim_copy(std::string_view text) { return TextUtils::trim(text); }

std::string encode_uri_component(std::string_view text) {
    std::string encoded;
    encoded.reserve(text.size());
    for (unsigned char byte : text) {
        const bool is_unreserved =
            (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') ||
            (byte >= '0' && byte <= '9') || byte == '-' || byte == '_' || byte == '.' ||
            byte == '~';
        if (is_unreserved) {
            encoded.push_back(static_cast<char>(byte));
        } else {
            char hex_escape[4];
            std::snprintf(hex_escape, sizeof(hex_escape), "%%%02X", static_cast<unsigned int>(byte));
            encoded.append(hex_escape, 3);
        }
    }
    return encoded;
}

std::string sanitize_upload_filename(const std::string& filename) {
    std::string sanitized;
    sanitized.reserve(filename.size());
    for (char character : filename) {
        if (character == '"') {
            sanitized.push_back('\'');
        } else if (character == '\r' || character == '\n') {
            sanitized.push_back(' ');
        } else {
            sanitized.push_back(character);
        }
    }
    return sanitized.empty() ? "upload" : sanitized;
}

std::optional<std::int64_t> try_parse_strict_int64(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    std::int64_t parsed_value = 0;
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    const auto [parse_end, parse_error] = std::from_chars(begin, end, parsed_value);
    if (parse_error == std::errc{} && parse_end == end) {
        return parsed_value;
    }
    return std::nullopt;
}

nlohmann::json settings_to_json(const ProjectSettings& settings) {
    return nlohmann::json{
        {"tone", settings.tone},
        {"writing_style", settings.writing_style},
        {"academic_level", settings.academic_level},
        {"language", settings.language},
        {"essay_type", settings.essay_type},
        {"additional_instructions", settings.additional_instructions},
    };
}

std::string extract_http_error_message(int status_code, const std::string& response_body) {
    const auto parsed_json = nlohmann::json::parse(response_body, nullptr, false);
    if (!parsed_json.is_discarded() && parsed_json.is_object()) {
        const auto error_field = parsed_json.find("error");
        if (error_field != parsed_json.end() && error_field->is_string() &&
            !error_field->get_ref<const std::string&>().empty()) {
            return error_field->get<std::string>();
        }
    }
    return "Backend request failed with status " + std::to_string(status_code) + ".";
}

std::size_t string_write_callback(
    char* data,
    std::size_t element_size,
    std::size_t element_count,
    void* userdata) {
    const std::size_t byte_count = element_size * element_count;
    auto* response_body = static_cast<std::string*>(userdata);
    response_body->append(data, byte_count);
    return byte_count;
}

struct HttpResponse {
    int status_code = 0;
    std::string body;
    std::string transport_error;
};

HttpResponse perform_request(
    const std::string& url,
    const char* method,
    const std::optional<std::string>& json_body = std::nullopt) {
    HttpResponse response;
    CurlHandle curl;
    if (!curl.handle) {
        response.transport_error = "Failed to initialize HTTP client.";
        return response;
    }

    char curl_error_buffer[CURL_ERROR_SIZE] = {};
    CurlHeaderList headers;
    headers.append("Accept: application/json");
    headers.append("Expect:");

    curl_easy_setopt(curl.handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.handle, CURLOPT_CONNECTTIMEOUT, kConnectTimeoutSeconds);
    curl_easy_setopt(curl.handle, CURLOPT_ERRORBUFFER, curl_error_buffer);
    curl_easy_setopt(curl.handle, CURLOPT_WRITEFUNCTION, string_write_callback);
    curl_easy_setopt(curl.handle, CURLOPT_WRITEDATA, &response.body);

    const std::string_view http_method(method);
    if (http_method == "POST") {
        curl_easy_setopt(curl.handle, CURLOPT_POST, 1L);
    } else if (http_method != "GET") {
        curl_easy_setopt(curl.handle, CURLOPT_CUSTOMREQUEST, method);
    }

    if (json_body.has_value()) {
        headers.append("Content-Type: application/json");
        curl_easy_setopt(curl.handle, CURLOPT_POSTFIELDS, json_body->c_str());
        curl_easy_setopt(
            curl.handle,
            CURLOPT_POSTFIELDSIZE_LARGE,
            static_cast<curl_off_t>(json_body->size()));
    } else if (http_method == "POST") {
        headers.append("Content-Type:");
        curl_easy_setopt(curl.handle, CURLOPT_POSTFIELDS, "");
        curl_easy_setopt(curl.handle, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(0));
    }

    curl_easy_setopt(curl.handle, CURLOPT_HTTPHEADER, headers.head);

    const CURLcode curl_result = curl_easy_perform(curl.handle);
    if (curl_result != CURLE_OK) {
        response.status_code = 0;
        response.transport_error = (curl_error_buffer[0] != '\0')
                                       ? std::string(curl_error_buffer)
                                       : std::string(curl_easy_strerror(curl_result));
        return response;
    }

    long http_code = 0;
    curl_easy_getinfo(curl.handle, CURLINFO_RESPONSE_CODE, &http_code);
    response.status_code = static_cast<int>(http_code);
    return response;
}

ApiResult<nlohmann::json> request_json(
    const std::string& url,
    const char* method,
    const std::optional<std::string>& json_body = std::nullopt) {
    const auto response = perform_request(url, method, json_body);
    if (!response.transport_error.empty()) {
        return ApiResult<nlohmann::json>::failure(0, response.transport_error);
    }
    if (response.status_code < 200 || response.status_code >= 300) {
        return ApiResult<nlohmann::json>::failure(
            response.status_code, extract_http_error_message(response.status_code, response.body));
    }
    auto parsed_json = nlohmann::json::parse(response.body, nullptr, false);
    if (parsed_json.is_discarded()) {
        return ApiResult<nlohmann::json>::failure(
            response.status_code, "Backend returned invalid JSON.");
    }
    return ApiResult<nlohmann::json>::success(std::move(parsed_json));
}

EmptyResult request_empty(
    const std::string& url,
    const char* method,
    const std::optional<std::string>& json_body = std::nullopt) {
    const auto response = perform_request(url, method, json_body);
    if (!response.transport_error.empty()) {
        return EmptyResult::failure(0, response.transport_error);
    }
    if (response.status_code < 200 || response.status_code >= 300) {
        return EmptyResult::failure(
            response.status_code, extract_http_error_message(response.status_code, response.body));
    }
    return EmptyResult::success();
}

struct ChatStreamContext {
    CURL* curl_handle = nullptr;
    NdjsonStreamParser parser;
    const std::atomic<bool>* cancel_flag = nullptr;
    std::string error_body;
    bool cancelled = false;
    bool saw_non_2xx = false;
    int http_code = 0;

    ChatStreamContext(
        CURL* handle,
        NdjsonStreamParser::EventCallback on_event,
        const std::atomic<bool>* cancel)
        : curl_handle(handle), parser(std::move(on_event)), cancel_flag(cancel) {}
};

std::size_t chat_stream_write_callback(
    char* data,
    std::size_t element_size,
    std::size_t element_count,
    void* userdata) {
    const std::size_t byte_count = element_size * element_count;
    auto* stream_context = static_cast<ChatStreamContext*>(userdata);

    if (stream_context->cancel_flag &&
        stream_context->cancel_flag->load(std::memory_order_acquire)) {
        stream_context->cancelled = true;
        return 0;
    }

    if (stream_context->http_code == 0 && stream_context->curl_handle) {
        long response_code = 0;
        curl_easy_getinfo(stream_context->curl_handle, CURLINFO_RESPONSE_CODE, &response_code);
        stream_context->http_code = static_cast<int>(response_code);
        stream_context->saw_non_2xx =
            (stream_context->http_code < 200 || stream_context->http_code >= 300);
    }

    if (stream_context->saw_non_2xx) {
        stream_context->error_body.append(data, byte_count);
        return byte_count;
    }

    stream_context->parser.feed(std::string_view(data, byte_count));

    if (stream_context->cancel_flag &&
        stream_context->cancel_flag->load(std::memory_order_acquire)) {
        stream_context->cancelled = true;
        return 0;
    }
    return byte_count;
}

int chat_stream_xferinfo_callback(
    void* clientp,
    curl_off_t /*dltotal*/,
    curl_off_t /*dlnow*/,
    curl_off_t /*ultotal*/,
    curl_off_t /*ulnow*/) {
    auto* stream_context = static_cast<ChatStreamContext*>(clientp);
    if (stream_context->cancel_flag &&
        stream_context->cancel_flag->load(std::memory_order_acquire)) {
        stream_context->cancelled = true;
        return 1;
    }
    return 0;
}

std::string project_url(const std::string& base_url, const std::string& project_id) {
    return base_url + "/api/projects/" + encode_uri_component(project_id);
}

DocumentEmbeddingStatus parse_embedding_status(const nlohmann::json& payload) {
    DocumentEmbeddingStatus status;
    if (payload.contains("state") && payload["state"].is_string()) {
        const std::string raw_state = payload["state"].get<std::string>();
        if (raw_state == "embedding") {
            status.state = EmbeddingState::Embedding;
        } else if (raw_state == "ready") {
            status.state = EmbeddingState::Ready;
        } else if (raw_state == "failed") {
            status.state = EmbeddingState::Failed;
        } else {
            status.state = EmbeddingState::Off;
        }
    }
    if (payload.contains("connection_id") && payload["connection_id"].is_number_integer()) {
        status.connection_id = payload["connection_id"].get<std::int64_t>();
    }
    if (payload.contains("model") && payload["model"].is_string()) {
        status.model = payload["model"].get<std::string>();
    }
    if (payload.contains("embedded") && payload["embedded"].is_number_integer()) {
        status.embedded = payload["embedded"].get<std::int64_t>();
    }
    if (payload.contains("total") && payload["total"].is_number_integer()) {
        status.total = payload["total"].get<std::int64_t>();
    }
    if (payload.contains("error") && payload["error"].is_string()) {
        status.error = payload["error"].get<std::string>();
    }
    return status;
}

}  // namespace

std::string resolve_api_base_url() {
    if (const char* env_base_url = std::getenv("COWRITER_API_BASE_URL");
        env_base_url && *env_base_url != '\0') {
        std::string url = trim_copy(env_base_url);
        while (!url.empty() && url.back() == '/') {
            url.pop_back();
        }
        if (!url.empty()) {
            return url;
        }
    }
    return "http://127.0.0.1:5000";
}

CowriterApi::CowriterApi(std::string base_url) : base_url_(trim_copy(base_url)) {
    while (!base_url_.empty() && base_url_.back() == '/') {
        base_url_.pop_back();
    }
    if (base_url_.empty()) {
        base_url_ = "http://127.0.0.1:5000";
    }
}

CowriterApi::~CowriterApi() = default;

ApiResult<std::vector<Project>> CowriterApi::list_projects() const {
    auto json_response = request_json(base_url_ + "/api/projects", "GET");
    if (!json_response.ok()) {
        return ApiResult<std::vector<Project>>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_array()) {
        return ApiResult<std::vector<Project>>::failure(
            502, "Backend returned an invalid project list.");
    }
    return ApiResult<std::vector<Project>>::success(
        normalize::normalize_projects(*json_response.value));
}

ApiResult<Project> CowriterApi::create_project(const CreateProjectInput& input) const {
    nlohmann::json request_body = {
        {"name", input.name},
        {"description", input.settings ? settings_to_json(*input.settings) : nlohmann::json(nullptr)},
        {"path", input.path ? nlohmann::json(*input.path) : nlohmann::json(nullptr)},
    };
    auto json_response = request_json(base_url_ + "/api/projects", "POST", request_body.dump());
    if (!json_response.ok()) {
        return ApiResult<Project>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<Project>::failure(502, "Backend returned an invalid project.");
    }
    return ApiResult<Project>::success(normalize::normalize_project(*json_response.value));
}

ApiResult<Project> CowriterApi::update_project(
    const std::string& project_id,
    const ProjectUpdate& update) const {
    nlohmann::json request_body = nlohmann::json::object();
    if (update.title.has_value()) {
        request_body["name"] = *update.title;
    }
    if (update.settings.has_value()) {
        request_body["description"] = settings_to_json(*update.settings);
    }
    if (update.prompt_overrides.has_value()) {
        request_body["prompt_overrides"] = *update.prompt_overrides;
    }
    if (update.path.has_value()) {
        request_body["path"] = *update.path;
    }
    auto json_response = request_json(project_url(base_url_, project_id), "PUT", request_body.dump());
    if (!json_response.ok()) {
        return ApiResult<Project>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<Project>::failure(502, "Backend returned an invalid project.");
    }
    return ApiResult<Project>::success(normalize::normalize_project(*json_response.value));
}

EmptyResult CowriterApi::delete_project(const std::string& project_id) const {
    return request_empty(project_url(base_url_, project_id), "DELETE");
}

EmptyResult CowriterApi::mark_project_opened(const std::string& project_id) const {
    return request_empty(project_url(base_url_, project_id) + "/open", "POST");
}

EmptyResult CowriterApi::delete_conversation(const std::string& project_id) const {
    return request_empty(project_url(base_url_, project_id) + "/conversation", "DELETE");
}

ApiResult<ConversationStats> CowriterApi::get_conversation_stats(
    const std::string& project_id) const {
    auto json_response =
        request_json(project_url(base_url_, project_id) + "/conversation/stats", "GET");
    if (!json_response.ok()) {
        return ApiResult<ConversationStats>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<ConversationStats>::failure(
            502, "Backend returned invalid conversation statistics.");
    }
    return ApiResult<ConversationStats>::success(
        normalize::normalize_conversation_stats(*json_response.value));
}

EmptyResult CowriterApi::stream_chat(
    const ChatRequest& request,
    const std::function<void(const ChatStreamEvent&)>& on_event,
    const std::atomic<bool>* cancel_flag) const {
    if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
        return EmptyResult::failure(499, "Chat stream cancelled.");
    }

    nlohmann::json request_body = nlohmann::json::object();
    if (auto numeric_project_id = try_parse_strict_int64(request.project_id)) {
        request_body["project_id"] = *numeric_project_id;
    } else if (!request.project_id.empty()) {
        request_body["project_id"] = request.project_id;
    } else {
        request_body["project_id"] = nullptr;
    }
    request_body["connection_id"] = request.connection_id;
    request_body["provider"] = request.provider;
    request_body["model"] = request.model;
    request_body["message"] = request.message;
    request_body["title"] =
        request.project_title ? nlohmann::json(*request.project_title) : nlohmann::json(nullptr);
    request_body["description"] = request.project_description
                                      ? nlohmann::json(*request.project_description)
                                      : nlohmann::json(nullptr);
    request_body["system_prompt"] =
        request.system_prompt ? nlohmann::json(*request.system_prompt) : nlohmann::json(nullptr);

    nlohmann::json history_json = nlohmann::json::array();
    for (const auto& history_message : request.history) {
        history_json.push_back({
            {"role", history_message.role == Role::User ? "user" : "assistant"},
            {"content", history_message.content},
        });
    }
    request_body["history"] = std::move(history_json);
    const std::string payload = request_body.dump();

    CurlHandle curl;
    if (!curl.handle) {
        return EmptyResult::failure(0, "Failed to initialize HTTP client.");
    }

    char curl_error_buffer[CURL_ERROR_SIZE] = {};
    CurlHeaderList headers;
    headers.append("Content-Type: application/json");
    headers.append("Accept: application/x-ndjson, application/json");
    headers.append("Expect:");

    ChatStreamContext stream_context(curl.handle, on_event, cancel_flag);
    const std::string url = base_url_ + "/api/chat";

    curl_easy_setopt(curl.handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.handle, CURLOPT_CONNECTTIMEOUT, kConnectTimeoutSeconds);
    curl_easy_setopt(curl.handle, CURLOPT_ERRORBUFFER, curl_error_buffer);
    curl_easy_setopt(curl.handle, CURLOPT_POST, 1L);
    curl_easy_setopt(curl.handle, CURLOPT_POSTFIELDS, payload.c_str());
    curl_easy_setopt(
        curl.handle,
        CURLOPT_POSTFIELDSIZE_LARGE,
        static_cast<curl_off_t>(payload.size()));
    curl_easy_setopt(curl.handle, CURLOPT_HTTPHEADER, headers.head);
    curl_easy_setopt(curl.handle, CURLOPT_WRITEFUNCTION, chat_stream_write_callback);
    curl_easy_setopt(curl.handle, CURLOPT_WRITEDATA, &stream_context);
    curl_easy_setopt(curl.handle, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.handle, CURLOPT_XFERINFOFUNCTION, chat_stream_xferinfo_callback);
    curl_easy_setopt(curl.handle, CURLOPT_XFERINFODATA, &stream_context);

    const CURLcode curl_result = curl_easy_perform(curl.handle);
    if (stream_context.cancelled ||
        (cancel_flag && cancel_flag->load(std::memory_order_acquire) &&
         (curl_result == CURLE_ABORTED_BY_CALLBACK || curl_result == CURLE_WRITE_ERROR))) {
        return EmptyResult::failure(499, "Chat stream cancelled.");
    }

    if (curl_result != CURLE_OK) {
        const std::string error_message = (curl_error_buffer[0] != '\0')
                                              ? std::string(curl_error_buffer)
                                              : std::string(curl_easy_strerror(curl_result));
        return EmptyResult::failure(0, error_message);
    }

    long http_code = 0;
    curl_easy_getinfo(curl.handle, CURLINFO_RESPONSE_CODE, &http_code);
    const int status_code = static_cast<int>(http_code);
    if (status_code < 200 || status_code >= 300) {
        return EmptyResult::failure(
            status_code, extract_http_error_message(status_code, stream_context.error_body));
    }

    stream_context.parser.finish();
    return EmptyResult::success();
}

ApiResult<std::vector<ProjectDocument>> CowriterApi::list_documents(
    const std::string& project_id) const {
    auto json_response = request_json(project_url(base_url_, project_id) + "/documents", "GET");
    if (!json_response.ok()) {
        return ApiResult<std::vector<ProjectDocument>>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_array()) {
        return ApiResult<std::vector<ProjectDocument>>::failure(
            502, "Backend returned an invalid document list.");
    }
    return ApiResult<std::vector<ProjectDocument>>::success(
        normalize::normalize_documents(*json_response.value));
}

ApiResult<ProjectDocument> CowriterApi::upload_document(
    const std::string& project_id,
    const std::string& file_path) const {
    std::error_code filesystem_error;
    const std::filesystem::path document_path(file_path);
    if (!std::filesystem::exists(document_path, filesystem_error) ||
        !std::filesystem::is_regular_file(document_path, filesystem_error)) {
        return ApiResult<ProjectDocument>::failure(
            400, "Document file does not exist: " + file_path);
    }
    {
        std::ifstream file_probe(document_path, std::ios::binary);
        if (!file_probe.is_open()) {
            return ApiResult<ProjectDocument>::failure(
                400, "Document file could not be opened: " + file_path);
        }
    }

    CurlHandle curl;
    if (!curl.handle) {
        return ApiResult<ProjectDocument>::failure(0, "Failed to initialize HTTP client.");
    }

    CurlMimeForm mime_form(curl.handle);
    if (!mime_form.form) {
        return ApiResult<ProjectDocument>::failure(0, "Failed to initialize multipart upload.");
    }

    curl_mimepart* file_part = curl_mime_addpart(mime_form.form);
    if (!file_part) {
        return ApiResult<ProjectDocument>::failure(0, "Failed to construct multipart payload.");
    }

    const std::string safe_filename = sanitize_upload_filename(document_path.filename().string());
    curl_mime_name(file_part, "file");
    if (curl_mime_filedata(file_part, file_path.c_str()) != CURLE_OK) {
        return ApiResult<ProjectDocument>::failure(
            400, "Failed to attach document file: " + file_path);
    }
    curl_mime_filename(file_part, safe_filename.c_str());

    char curl_error_buffer[CURL_ERROR_SIZE] = {};
    std::string response_body;
    CurlHeaderList headers;
    headers.append("Accept: application/json");
    headers.append("Expect:");

    const std::string url = project_url(base_url_, project_id) + "/documents";
    curl_easy_setopt(curl.handle, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.handle, CURLOPT_CONNECTTIMEOUT, kConnectTimeoutSeconds);
    curl_easy_setopt(curl.handle, CURLOPT_ERRORBUFFER, curl_error_buffer);
    curl_easy_setopt(curl.handle, CURLOPT_HTTPHEADER, headers.head);
    curl_easy_setopt(curl.handle, CURLOPT_MIMEPOST, mime_form.form);
    curl_easy_setopt(curl.handle, CURLOPT_WRITEFUNCTION, string_write_callback);
    curl_easy_setopt(curl.handle, CURLOPT_WRITEDATA, &response_body);

    const CURLcode curl_result = curl_easy_perform(curl.handle);
    if (curl_result != CURLE_OK) {
        const std::string error_message = (curl_error_buffer[0] != '\0')
                                              ? std::string(curl_error_buffer)
                                              : std::string(curl_easy_strerror(curl_result));
        return ApiResult<ProjectDocument>::failure(0, error_message);
    }

    long http_code = 0;
    curl_easy_getinfo(curl.handle, CURLINFO_RESPONSE_CODE, &http_code);
    const int status_code = static_cast<int>(http_code);
    if (status_code < 200 || status_code >= 300) {
        return ApiResult<ProjectDocument>::failure(
            status_code, extract_http_error_message(status_code, response_body));
    }

    const auto parsed_json = nlohmann::json::parse(response_body, nullptr, false);
    if (parsed_json.is_discarded() || !parsed_json.is_object()) {
        return ApiResult<ProjectDocument>::failure(
            status_code, "Backend returned an invalid document.");
    }
    return ApiResult<ProjectDocument>::success(normalize::normalize_document(parsed_json));
}

ApiResult<std::vector<Memory>> CowriterApi::list_memories(const std::string& project_id) const {
    auto json_response = request_json(project_url(base_url_, project_id) + "/memories", "GET");
    if (!json_response.ok()) {
        return ApiResult<std::vector<Memory>>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_array()) {
        return ApiResult<std::vector<Memory>>::failure(
            502, "Backend returned an invalid memory list.");
    }
    return ApiResult<std::vector<Memory>>::success(
        normalize::normalize_memories(*json_response.value));
}

ApiResult<std::vector<SupportedProvider>> CowriterApi::list_supported_providers() const {
    auto json_response = request_json(base_url_ + "/api/providers/", "GET");
    if (!json_response.ok()) {
        return ApiResult<std::vector<SupportedProvider>>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_array()) {
        return ApiResult<std::vector<SupportedProvider>>::failure(
            502, "Backend returned an invalid provider list.");
    }
    return ApiResult<std::vector<SupportedProvider>>::success(
        normalize::normalize_supported_providers(*json_response.value));
}

ApiResult<std::vector<ProviderConnection>> CowriterApi::list_connections() const {
    auto json_response = request_json(base_url_ + "/api/provider-connections/", "GET");
    if (!json_response.ok()) {
        return ApiResult<std::vector<ProviderConnection>>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_array()) {
        return ApiResult<std::vector<ProviderConnection>>::failure(
            502, "Backend returned an invalid provider connection list.");
    }
    return ApiResult<std::vector<ProviderConnection>>::success(
        normalize::normalize_connections(*json_response.value));
}

ApiResult<std::vector<ProviderModel>> CowriterApi::list_models(std::int64_t connection_id) const {
    const std::string url =
        base_url_ + "/api/provider-connections/" + std::to_string(connection_id) + "/models";
    auto json_response = request_json(url, "GET");
    if (!json_response.ok()) {
        return ApiResult<std::vector<ProviderModel>>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    const bool has_valid_shape =
        json_response.value->is_array() ||
        (json_response.value->is_object() && json_response.value->contains("models") &&
         (*json_response.value)["models"].is_array());
    if (!has_valid_shape) {
        return ApiResult<std::vector<ProviderModel>>::failure(
            502, "Backend returned an invalid provider model list.");
    }
    return ApiResult<std::vector<ProviderModel>>::success(
        normalize::normalize_models(*json_response.value));
}

ApiResult<ConnectResult> CowriterApi::connect_provider(const ConnectProviderInput& input) const {
    nlohmann::json request_body = {
        {"auth_method", auth_method_wire(input.auth_method)},
        {"api_key", input.api_key ? nlohmann::json(*input.api_key) : nlohmann::json(nullptr)},
        {"account_label",
         input.account_label ? nlohmann::json(*input.account_label) : nlohmann::json(nullptr)},
        {"server_url",
         input.server_url ? nlohmann::json(*input.server_url) : nlohmann::json(nullptr)},
    };
    const std::string url =
        base_url_ + "/api/providers/" + encode_uri_component(input.provider_id) + "/connect";
    auto json_response = request_json(url, "POST", request_body.dump());
    if (!json_response.ok()) {
        return ApiResult<ConnectResult>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    auto connect_result = normalize::normalize_connect_result(*json_response.value);
    if (!connect_result.connected.has_value() && !connect_result.authorize.has_value()) {
        return ApiResult<ConnectResult>::failure(502, "Backend returned an invalid connect response.");
    }
    return ApiResult<ConnectResult>::success(std::move(connect_result));
}

EmptyResult CowriterApi::disconnect_provider(std::int64_t connection_id) const {
    const std::string url =
        base_url_ + "/api/provider-connections/" + std::to_string(connection_id);
    return request_empty(url, "DELETE");
}

ApiResult<OAuthConnectionStatus> CowriterApi::poll_oauth_status(
    const std::string& provider_id,
    const std::string& attempt_id) const {
    const std::string url = base_url_ + "/api/providers/" + encode_uri_component(provider_id) +
                            "/oauth/status/" + encode_uri_component(attempt_id);
    auto json_response = request_json(url, "GET");
    if (!json_response.ok()) {
        return ApiResult<OAuthConnectionStatus>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<OAuthConnectionStatus>::failure(
            502, "Backend returned an invalid OAuth status.");
    }
    return ApiResult<OAuthConnectionStatus>::success(
        normalize::normalize_oauth_status(*json_response.value));
}

ApiResult<ProjectSettingsSuggestion> CowriterApi::suggest_project_settings(
    const SuggestSettingsRequest& request) const {
    nlohmann::json request_body = {
        {"connection_id", request.connection_id},
        {"provider", request.provider},
        {"model", request.model},
        {"brief", request.brief ? nlohmann::json(*request.brief) : nlohmann::json(nullptr)},
        {"path", request.path ? nlohmann::json(*request.path) : nlohmann::json(nullptr)},
    };
    auto json_response =
        request_json(base_url_ + "/api/projects/suggest-settings", "POST", request_body.dump());
    if (!json_response.ok()) {
        return ApiResult<ProjectSettingsSuggestion>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<ProjectSettingsSuggestion>::failure(
            502, "Backend returned an invalid settings suggestion.");
    }
    const auto& payload = *json_response.value;
    auto read_optional_string = [&](const char* key) -> std::optional<std::string> {
        const auto entry = payload.find(key);
        if (entry == payload.end() || !entry->is_string()) {
            return std::nullopt;
        }
        const std::string value = trim_copy(entry->get<std::string>());
        return value.empty() ? std::nullopt : std::optional<std::string>(value);
    };

    ProjectSettingsSuggestion suggestion;
    suggestion.title = read_optional_string("title");
    suggestion.settings.tone = read_optional_string("tone");
    suggestion.settings.writing_style = read_optional_string("writing_style");
    suggestion.settings.academic_level = read_optional_string("academic_level");
    suggestion.settings.language = read_optional_string("language");
    suggestion.settings.essay_type = read_optional_string("essay_type");
    suggestion.essay_file = read_optional_string("essay_file");
    return ApiResult<ProjectSettingsSuggestion>::success(std::move(suggestion));
}

ApiResult<std::vector<PromptSection>> CowriterApi::list_prompt_sections() const {
    auto json_response = request_json(base_url_ + "/api/chat/prompt-sections", "GET");
    if (!json_response.ok()) {
        return ApiResult<std::vector<PromptSection>>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_array()) {
        return ApiResult<std::vector<PromptSection>>::failure(
            502, "Backend returned an invalid prompt sections list.");
    }
    std::vector<PromptSection> sections;
    for (const auto& entry : *json_response.value) {
        if (!entry.is_object()) {
            continue;
        }
        PromptSection section;
        if (entry.contains("key") && entry["key"].is_string()) {
            section.key = entry["key"].get<std::string>();
        }
        if (entry.contains("label") && entry["label"].is_string()) {
            section.label = entry["label"].get<std::string>();
        }
        if (entry.contains("description") && entry["description"].is_string()) {
            section.description = entry["description"].get<std::string>();
        }
        if (entry.contains("default") && entry["default"].is_string()) {
            section.default_text = entry["default"].get<std::string>();
        }
        if (entry.contains("tools") && entry["tools"].is_array()) {
            for (const auto& tool_entry : entry["tools"]) {
                if (tool_entry.is_string()) {
                    section.tools.push_back(tool_entry.get<std::string>());
                }
            }
        }
        if (!section.key.empty()) {
            sections.push_back(std::move(section));
        }
    }
    return ApiResult<std::vector<PromptSection>>::success(std::move(sections));
}

EmptyResult CowriterApi::delete_document(
    const std::string& project_id, std::int64_t document_id) const {
    const std::string url = base_url_ + "/api/projects/" + encode_uri_component(project_id) +
                            "/documents/" + std::to_string(document_id);
    return request_empty(url, "DELETE");
}

ApiResult<ProjectDocument> CowriterApi::update_document_details(
    const std::string& project_id,
    std::int64_t document_id,
    const DocumentDetailsInput& details) const {
    nlohmann::json request_body = nlohmann::json::object();
    if (details.title.has_value()) {
        request_body["title"] = *details.title;
    }
    if (details.authors.has_value()) {
        request_body["authors"] = *details.authors;
    }
    if (details.year.has_value()) {
        request_body["year"] = details.year->has_value()
                                   ? nlohmann::json(**details.year)
                                   : nlohmann::json(nullptr);
    }
    if (details.language.has_value()) {
        request_body["language"] = details.language->has_value()
                                       ? nlohmann::json(**details.language)
                                       : nlohmann::json(nullptr);
    }
    const std::string url = project_url(base_url_, project_id) + "/documents/" +
                            std::to_string(document_id) + "/details";
    auto json_response = request_json(url, "PUT", request_body.dump());
    if (!json_response.ok()) {
        return ApiResult<ProjectDocument>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<ProjectDocument>::failure(502, "Backend returned an invalid document.");
    }
    return ApiResult<ProjectDocument>::success(normalize::normalize_document(*json_response.value));
}

EmptyResult CowriterApi::open_document(
    const std::string& project_id, std::int64_t document_id) const {
    const std::string url = project_url(base_url_, project_id) + "/documents/" +
                            std::to_string(document_id) + "/open";
    return request_empty(url, "POST");
}

ApiResult<ProjectDocument> CowriterApi::reindex_document(
    const std::string& project_id, std::int64_t document_id) const {
    const std::string url = base_url_ + "/api/projects/" + encode_uri_component(project_id) +
                            "/documents/" + std::to_string(document_id) + "/reindex";
    auto json_response = request_json(url, "POST", "{}");
    if (!json_response.ok()) {
        return ApiResult<ProjectDocument>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<ProjectDocument>::failure(502, "Backend returned an invalid document.");
    }
    return ApiResult<ProjectDocument>::success(normalize::normalize_document(*json_response.value));
}

ApiResult<std::vector<DocumentPage>> CowriterApi::list_document_pages(
    const std::string& project_id, std::int64_t document_id) const {
    const std::string url = base_url_ + "/api/projects/" + encode_uri_component(project_id) +
                            "/documents/" + std::to_string(document_id) + "/pages";
    auto json_response = request_json(url, "GET");
    if (!json_response.ok()) {
        return ApiResult<std::vector<DocumentPage>>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object() || !json_response.value->contains("pages") ||
        !(*json_response.value)["pages"].is_array()) {
        return ApiResult<std::vector<DocumentPage>>::failure(
            502, "Backend returned an invalid document pages response.");
    }
    std::vector<DocumentPage> pages;
    for (const auto& page_json : (*json_response.value)["pages"]) {
        if (!page_json.is_object()) {
            continue;
        }
        DocumentPage page;
        if (page_json.contains("number") && page_json["number"].is_number_integer()) {
            page.number = page_json["number"].get<std::int64_t>();
        }
        if (page_json.contains("text") && page_json["text"].is_string()) {
            page.text = page_json["text"].get<std::string>();
        }
        pages.push_back(std::move(page));
    }
    return ApiResult<std::vector<DocumentPage>>::success(std::move(pages));
}

ApiResult<std::vector<DocumentSearchHit>> CowriterApi::search_document(
    const std::string& project_id,
    std::int64_t document_id,
    const std::string& query) const {
    const std::string url = base_url_ + "/api/projects/" + encode_uri_component(project_id) +
                            "/documents/" + std::to_string(document_id) +
                            "/search?q=" + encode_uri_component(query);
    auto json_response = request_json(url, "GET");
    if (!json_response.ok()) {
        return ApiResult<std::vector<DocumentSearchHit>>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object() || !json_response.value->contains("results") ||
        !(*json_response.value)["results"].is_array()) {
        return ApiResult<std::vector<DocumentSearchHit>>::failure(
            502, "Backend returned an invalid document search response.");
    }
    std::vector<DocumentSearchHit> hits;
    for (const auto& hit_json : (*json_response.value)["results"]) {
        if (!hit_json.is_object()) {
            continue;
        }
        DocumentSearchHit hit;
        if (hit_json.contains("kind") && hit_json["kind"].is_string()) {
            hit.kind = hit_json["kind"].get<std::string>();
        }
        if (hit_json.contains("pages") && hit_json["pages"].is_string()) {
            hit.pages = hit_json["pages"].get<std::string>();
        }
        if (hit_json.contains("text") && hit_json["text"].is_string()) {
            hit.text = hit_json["text"].get<std::string>();
        }
        if (hit_json.contains("offset") && hit_json["offset"].is_number_integer()) {
            hit.offset = hit_json["offset"].get<std::int64_t>();
        }
        hits.push_back(std::move(hit));
    }
    return ApiResult<std::vector<DocumentSearchHit>>::success(std::move(hits));
}

ApiResult<DocumentEmbeddingStatus> CowriterApi::get_document_embedding_status(
    const std::string& project_id) const {
    const std::string url = base_url_ + "/api/projects/" + encode_uri_component(project_id) +
                            "/documents/embedding";
    auto json_response = request_json(url, "GET");
    if (!json_response.ok()) {
        return ApiResult<DocumentEmbeddingStatus>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<DocumentEmbeddingStatus>::failure(
            502, "Backend returned an invalid embedding status.");
    }
    return ApiResult<DocumentEmbeddingStatus>::success(
        parse_embedding_status(*json_response.value));
}

ApiResult<DocumentEmbeddingStatus> CowriterApi::set_embedding_model(
    const std::string& project_id,
    std::optional<std::int64_t> connection_id,
    const std::optional<std::string>& model_id) const {
    nlohmann::json request_body = nlohmann::json::object();
    if (!connection_id.has_value()) {
        request_body["connection_id"] = nullptr;
    } else {
        request_body["connection_id"] = *connection_id;
        if (model_id.has_value()) {
            request_body["model"] = *model_id;
        }
    }
    const std::string url = project_url(base_url_, project_id) + "/documents/embedding";
    auto json_response = request_json(url, "PUT", request_body.dump());
    if (!json_response.ok()) {
        return ApiResult<DocumentEmbeddingStatus>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<DocumentEmbeddingStatus>::failure(
            502, "Backend returned an invalid embedding status.");
    }
    return ApiResult<DocumentEmbeddingStatus>::success(
        parse_embedding_status(*json_response.value));
}

ApiResult<Memory> CowriterApi::create_memory(
    const std::string& project_id,
    const std::string& topic,
    const std::string& content,
    bool hidden) const {
    const std::string url =
        base_url_ + "/api/projects/" + encode_uri_component(project_id) + "/memories";
    nlohmann::json request_body = {{"topic", topic}, {"content", content}, {"hidden", hidden}};
    auto json_response = request_json(url, "POST", request_body.dump());
    if (!json_response.ok()) {
        return ApiResult<Memory>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<Memory>::failure(502, "Backend returned an invalid memory.");
    }
    return ApiResult<Memory>::success(normalize::normalize_memory(*json_response.value));
}

ApiResult<Memory> CowriterApi::update_memory(
    const std::string& project_id,
    std::int64_t memory_id,
    const MemoryChanges& changes) const {
    const std::string url = base_url_ + "/api/projects/" + encode_uri_component(project_id) +
                            "/memories/" + std::to_string(memory_id);
    nlohmann::json request_body = nlohmann::json::object();
    if (changes.topic.has_value()) {
        request_body["topic"] = *changes.topic;
    }
    if (changes.content.has_value()) {
        request_body["content"] = *changes.content;
    }
    if (changes.hidden.has_value()) {
        request_body["hidden"] = *changes.hidden;
    }
    auto json_response = request_json(url, "PUT", request_body.dump());
    if (!json_response.ok()) {
        return ApiResult<Memory>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<Memory>::failure(502, "Backend returned an invalid memory.");
    }
    return ApiResult<Memory>::success(normalize::normalize_memory(*json_response.value));
}

EmptyResult CowriterApi::delete_memory(
    const std::string& project_id, std::int64_t memory_id) const {
    const std::string url = base_url_ + "/api/projects/" + encode_uri_component(project_id) +
                            "/memories/" + std::to_string(memory_id);
    return request_empty(url, "DELETE");
}

ApiResult<std::string> CowriterApi::save_draft(
    const std::string& project_id, const std::optional<nlohmann::json>& draft) const {
    const std::string url =
        base_url_ + "/api/projects/" + encode_uri_component(project_id) + "/draft";
    nlohmann::json request_body = {
        {"draft", draft.has_value() ? *draft : nlohmann::json(nullptr)},
    };
    auto json_response = request_json(url, "PUT", request_body.dump());
    if (!json_response.ok()) {
        return ApiResult<std::string>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    std::string updated_at;
    if (json_response.value->is_object() && json_response.value->contains("updated_at") &&
        (*json_response.value)["updated_at"].is_string()) {
        updated_at = (*json_response.value)["updated_at"].get<std::string>();
    }
    return ApiResult<std::string>::success(std::move(updated_at));
}

ApiResult<ProofreadResult> CowriterApi::proofread_draft(const ProofreadRequest& request) const {
    const std::string url =
        base_url_ + "/api/projects/" + encode_uri_component(request.project_id) + "/proofread";
    nlohmann::json request_body = {
        {"connection_id", request.connection_id},
        {"provider", request.provider},
        {"model", request.model},
        {"text", request.text},
    };
    auto json_response = request_json(url, "POST", request_body.dump());
    if (!json_response.ok()) {
        return ApiResult<ProofreadResult>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<ProofreadResult>::failure(
            502, "Backend returned an invalid proofread result.");
    }
    const auto& payload = *json_response.value;
    ProofreadResult result;
    if (payload.contains("essay_file") && payload["essay_file"].is_string()) {
        result.essay_file = payload["essay_file"].get<std::string>();
    }
    if (payload.contains("essay_truncated") && payload["essay_truncated"].is_boolean()) {
        result.essay_truncated = payload["essay_truncated"].get<bool>();
    }
    if (payload.contains("topic") && payload["topic"].is_object()) {
        ProofreadTopic topic;
        if (payload["topic"].contains("on_topic") && payload["topic"]["on_topic"].is_boolean()) {
            topic.on_topic = payload["topic"]["on_topic"].get<bool>();
        }
        if (payload["topic"].contains("explanation") &&
            payload["topic"]["explanation"].is_string()) {
            topic.explanation = payload["topic"]["explanation"].get<std::string>();
        }
        result.topic = std::move(topic);
    }
    if (payload.contains("issues") && payload["issues"].is_array()) {
        for (const auto& issue_json : payload["issues"]) {
            if (!issue_json.is_object()) {
                continue;
            }
            ProofreadIssue issue;
            if (issue_json.contains("id") && issue_json["id"].is_string()) {
                issue.id = issue_json["id"].get<std::string>();
            }
            if (issue_json.contains("type") && issue_json["type"].is_string()) {
                const std::string raw_type = issue_json["type"].get<std::string>();
                if (raw_type == "spelling") {
                    issue.kind = IssueType::Spelling;
                } else if (raw_type == "grammar") {
                    issue.kind = IssueType::Grammar;
                } else if (raw_type == "claim") {
                    issue.kind = IssueType::Claim;
                } else if (raw_type == "source") {
                    issue.kind = IssueType::Source;
                } else {
                    issue.kind = IssueType::Style;
                }
            }
            if (issue_json.contains("start") && issue_json["start"].is_number_unsigned()) {
                issue.start = issue_json["start"].get<std::size_t>();
            }
            if (issue_json.contains("end") && issue_json["end"].is_number_unsigned()) {
                issue.end = issue_json["end"].get<std::size_t>();
            }
            if (issue_json.contains("quote") && issue_json["quote"].is_string()) {
                issue.quote = issue_json["quote"].get<std::string>();
            }
            if (issue_json.contains("explanation") && issue_json["explanation"].is_string()) {
                issue.explanation = issue_json["explanation"].get<std::string>();
            }
            if (issue_json.contains("suggestion") && issue_json["suggestion"].is_string()) {
                issue.suggestion = issue_json["suggestion"].get<std::string>();
            }
            result.issues.push_back(std::move(issue));
        }
    }
    return ApiResult<ProofreadResult>::success(std::move(result));
}

ApiResult<std::vector<Citation>> CowriterApi::list_citations(const std::string& project_id) const {
    const std::string url =
        base_url_ + "/api/projects/" + encode_uri_component(project_id) + "/citations";
    auto json_response = request_json(url, "GET");
    if (!json_response.ok()) {
        return ApiResult<std::vector<Citation>>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    const nlohmann::json* array_ptr = nullptr;
    if (json_response.value->is_array()) {
        array_ptr = &(*json_response.value);
    } else if (json_response.value->is_object() && json_response.value->contains("citations") &&
               (*json_response.value)["citations"].is_array()) {
        array_ptr = &(*json_response.value)["citations"];
    }
    if (!array_ptr) {
        return ApiResult<std::vector<Citation>>::failure(
            502, "Backend returned an invalid citations list.");
    }
    std::vector<Citation> citations;
    for (const auto& entry : *array_ptr) {
        if (entry.is_object()) {
            citations.push_back(normalize::normalize_citation(entry));
        }
    }
    return ApiResult<std::vector<Citation>>::success(std::move(citations));
}

ApiResult<Citation> CowriterApi::create_citation(
    const std::string& project_id, const NewCitationInput& input) const {
    const std::string url =
        base_url_ + "/api/projects/" + encode_uri_component(project_id) + "/citations";
    nlohmann::json request_body = {
        {"document_id", input.document_id},
        {"claim", input.claim},
        {"passage", input.passage ? nlohmann::json(*input.passage) : nlohmann::json(nullptr)},
        {"chunk_id", input.chunk_id ? nlohmann::json(*input.chunk_id) : nlohmann::json(nullptr)},
        {"page", input.page ? nlohmann::json(*input.page) : nlohmann::json(nullptr)},
    };
    auto json_response = request_json(url, "POST", request_body.dump());
    if (!json_response.ok()) {
        return ApiResult<Citation>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<Citation>::failure(502, "Backend returned an invalid citation.");
    }
    return ApiResult<Citation>::success(normalize::normalize_citation(*json_response.value));
}

EmptyResult CowriterApi::delete_citation(
    const std::string& project_id, std::int64_t citation_id) const {
    const std::string url = base_url_ + "/api/projects/" + encode_uri_component(project_id) +
                            "/citations/" + std::to_string(citation_id);
    return request_empty(url, "DELETE");
}

ApiResult<CitationImportResult> CowriterApi::import_essay_citations(
    const std::string& project_id) const {
    const std::string url = base_url_ + "/api/projects/" + encode_uri_component(project_id) +
                            "/citations/import-essay";
    auto json_response = request_json(url, "POST", "{}");
    if (!json_response.ok()) {
        return ApiResult<CitationImportResult>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<CitationImportResult>::failure(
            502, "Backend returned an invalid citation import response.");
    }
    const auto& payload = *json_response.value;
    CitationImportResult import_result;
    if (payload.contains("essay_file") && payload["essay_file"].is_string()) {
        import_result.essay_file = payload["essay_file"].get<std::string>();
    }
    if (payload.contains("imported") && payload["imported"].is_array()) {
        import_result.imported = payload["imported"].size();
    } else if (payload.contains("imported") && payload["imported"].is_number_unsigned()) {
        import_result.imported = payload["imported"].get<std::size_t>();
    }
    if (payload.contains("already_imported") && payload["already_imported"].is_number_unsigned()) {
        import_result.already_imported = payload["already_imported"].get<std::size_t>();
    }
    if (payload.contains("unmatched") && payload["unmatched"].is_array()) {
        for (const auto& entry : payload["unmatched"]) {
            if (!entry.is_object()) {
                continue;
            }
            UnmatchedCite unmatched;
            if (entry.contains("key") && entry["key"].is_string()) {
                unmatched.key = entry["key"].get<std::string>();
            }
            if (entry.contains("title") && entry["title"].is_string()) {
                unmatched.title = entry["title"].get<std::string>();
            }
            if (entry.contains("reason") && entry["reason"].is_string()) {
                unmatched.in_bibliography = (entry["reason"].get<std::string>() == "not_uploaded");
            }
            import_result.unmatched.push_back(std::move(unmatched));
        }
    }
    return ApiResult<CitationImportResult>::success(std::move(import_result));
}

ApiResult<CorroborationResult> CowriterApi::corroborate_draft(
    const ProofreadRequest& request) const {
    const std::string url =
        base_url_ + "/api/projects/" + encode_uri_component(request.project_id) + "/corroborate";
    nlohmann::json request_body = {
        {"connection_id", request.connection_id},
        {"provider", request.provider},
        {"model", request.model},
        {"text", request.text},
    };
    auto json_response = request_json(url, "POST", request_body.dump());
    if (!json_response.ok()) {
        return ApiResult<CorroborationResult>::failure(
            json_response.error->status_code, json_response.error->message);
    }
    if (!json_response.value->is_object()) {
        return ApiResult<CorroborationResult>::failure(
            502, "Backend returned an invalid corroboration response.");
    }
    const auto& payload = *json_response.value;
    CorroborationResult result;
    if (payload.contains("claims_checked") && payload["claims_checked"].is_number_unsigned()) {
        result.claims_checked = payload["claims_checked"].get<std::size_t>();
    }
    if (payload.contains("note") && payload["note"].is_string()) {
        result.note = payload["note"].get<std::string>();
    }
    if (payload.contains("findings") && payload["findings"].is_array()) {
        for (const auto& finding : payload["findings"]) {
            if (!finding.is_object()) {
                continue;
            }
            ProofreadIssue issue;
            const std::string verdict_text =
                (finding.contains("verdict") && finding["verdict"].is_string())
                    ? finding["verdict"].get<std::string>()
                    : "";
            const bool is_supported = (verdict_text == "supports");
            issue.kind = is_supported ? IssueType::Source : IssueType::Claim;
            if (finding.contains("id") && finding["id"].is_string()) {
                issue.id = finding["id"].get<std::string>();
            }
            if (finding.contains("start") && finding["start"].is_number_unsigned()) {
                issue.start = finding["start"].get<std::size_t>();
            }
            if (finding.contains("end") && finding["end"].is_number_unsigned()) {
                issue.end = finding["end"].get<std::size_t>();
            }
            if (finding.contains("quote") && finding["quote"].is_string()) {
                issue.quote = finding["quote"].get<std::string>();
            }
            if (finding.contains("explanation") && finding["explanation"].is_string()) {
                issue.explanation = finding["explanation"].get<std::string>();
            }
            IssueSource source_info;
            source_info.verdict = is_supported ? Verdict::Supports : Verdict::Contradicts;
            if (finding.contains("document_id") && finding["document_id"].is_number_integer()) {
                source_info.document_id = finding["document_id"].get<std::int64_t>();
            }
            if (finding.contains("filename") && finding["filename"].is_string()) {
                source_info.filename = finding["filename"].get<std::string>();
            }
            if (finding.contains("chunk_id") && finding["chunk_id"].is_number_integer()) {
                source_info.chunk_id = finding["chunk_id"].get<std::int64_t>();
            }
            if (finding.contains("page") && finding["page"].is_number_integer()) {
                source_info.page = finding["page"].get<std::int64_t>();
            }
            if (finding.contains("passage") && finding["passage"].is_string()) {
                source_info.passage = finding["passage"].get<std::string>();
            }
            if (finding.contains("number") && finding["number"].is_number_integer()) {
                source_info.number = finding["number"].get<std::int64_t>();
            }
            issue.source = std::move(source_info);
            result.issues.push_back(std::move(issue));
        }
    }
    return ApiResult<CorroborationResult>::success(std::move(result));
}

}  // namespace cowriter
