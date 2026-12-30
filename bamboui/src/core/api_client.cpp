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

namespace cowriter {
namespace {

constexpr long kConnectTimeoutSeconds = 5L;

void ensure_curl_global_init() {
    static std::once_flag flag;
    std::call_once(flag, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

struct CurlHandle {
    CURL* ptr = nullptr;
    CurlHandle() {
        ensure_curl_global_init();
        ptr = curl_easy_init();
    }
    ~CurlHandle() {
        if (ptr) {
            curl_easy_cleanup(ptr);
        }
    }
    CurlHandle(const CurlHandle&) = delete;
    CurlHandle& operator=(const CurlHandle&) = delete;
};

struct CurlSlist {
    curl_slist* ptr = nullptr;
    ~CurlSlist() {
        if (ptr) {
            curl_slist_free_all(ptr);
        }
    }
    void append(const char* header) { ptr = curl_slist_append(ptr, header); }
    CurlSlist() = default;
    CurlSlist(const CurlSlist&) = delete;
    CurlSlist& operator=(const CurlSlist&) = delete;
};

struct CurlMime {
    curl_mime* ptr = nullptr;
    explicit CurlMime(CURL* curl) : ptr(curl ? curl_mime_init(curl) : nullptr) {}
    ~CurlMime() {
        if (ptr) {
            curl_mime_free(ptr);
        }
    }
    CurlMime(const CurlMime&) = delete;
    CurlMime& operator=(const CurlMime&) = delete;
};

std::string trim_copy(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
        text.remove_suffix(1);
    }
    return std::string(text);
}

std::string encode_uri_component(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char byte : text) {
        const bool unreserved =
            (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') ||
            (byte >= '0' && byte <= '9') || byte == '-' || byte == '_' || byte == '.' ||
            byte == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(byte));
        } else {
            char buf[4];
            std::snprintf(buf, sizeof(buf), "%%%02X", static_cast<unsigned int>(byte));
            out.append(buf, 3);
        }
    }
    return out;
}

std::string sanitize_upload_filename(const std::string& name) {
    std::string out;
    out.reserve(name.size());
    for (char ch : name) {
        if (ch == '"') {
            out.push_back('\'');
        } else if (ch == '\r' || ch == '\n') {
            out.push_back(' ');
        } else {
            out.push_back(ch);
        }
    }
    return out.empty() ? "upload" : out;
}

std::optional<std::int64_t> try_parse_strict_int64(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    std::int64_t value = 0;
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(begin, end, value);
    if (ec == std::errc{} && ptr == end) {
        return value;
    }
    return std::nullopt;
}

nlohmann::json settings_to_json(const ProjectSettings& s) {
    return nlohmann::json{
        {"tone", s.tone},
        {"writing_style", s.writing_style},
        {"academic_level", s.academic_level},
        {"language", s.language},
        {"essay_type", s.essay_type},
        {"additional_instructions", s.additional_instructions},
    };
}

std::string extract_http_error_message(int status_code, const std::string& body) {
    const auto parsed = nlohmann::json::parse(body, nullptr, false);
    if (!parsed.is_discarded() && parsed.is_object()) {
        const auto it = parsed.find("error");
        if (it != parsed.end() && it->is_string() && !it->get_ref<const std::string&>().empty()) {
            return it->get<std::string>();
        }
    }
    return "Backend request failed with status " + std::to_string(status_code) + ".";
}

std::size_t string_write_callback(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    const std::size_t total = size * nmemb;
    auto* body = static_cast<std::string*>(userdata);
    body->append(ptr, total);
    return total;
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
    HttpResponse resp;
    CurlHandle curl;
    if (!curl.ptr) {
        resp.transport_error = "Failed to initialize HTTP client.";
        return resp;
    }

    char errbuf[CURL_ERROR_SIZE] = {};
    CurlSlist headers;
    headers.append("Accept: application/json");
    headers.append("Expect:");

    curl_easy_setopt(curl.ptr, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.ptr, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.ptr, CURLOPT_CONNECTTIMEOUT, kConnectTimeoutSeconds);
    curl_easy_setopt(curl.ptr, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(curl.ptr, CURLOPT_WRITEFUNCTION, string_write_callback);
    curl_easy_setopt(curl.ptr, CURLOPT_WRITEDATA, &resp.body);

    const std::string_view method_sv(method);
    if (method_sv == "POST") {
        curl_easy_setopt(curl.ptr, CURLOPT_POST, 1L);
    } else if (method_sv != "GET") {
        curl_easy_setopt(curl.ptr, CURLOPT_CUSTOMREQUEST, method);
    }

    if (json_body.has_value()) {
        headers.append("Content-Type: application/json");
        curl_easy_setopt(curl.ptr, CURLOPT_POSTFIELDS, json_body->c_str());
        curl_easy_setopt(
            curl.ptr,
            CURLOPT_POSTFIELDSIZE_LARGE,
            static_cast<curl_off_t>(json_body->size()));
    } else if (method_sv == "POST") {
        headers.append("Content-Type:");
        curl_easy_setopt(curl.ptr, CURLOPT_POSTFIELDS, "");
        curl_easy_setopt(curl.ptr, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(0));
    }

    curl_easy_setopt(curl.ptr, CURLOPT_HTTPHEADER, headers.ptr);

    const CURLcode rc = curl_easy_perform(curl.ptr);
    if (rc != CURLE_OK) {
        resp.status_code = 0;
        resp.transport_error =
            (errbuf[0] != '\0') ? std::string(errbuf) : std::string(curl_easy_strerror(rc));
        return resp;
    }

    long http_code = 0;
    curl_easy_getinfo(curl.ptr, CURLINFO_RESPONSE_CODE, &http_code);
    resp.status_code = static_cast<int>(http_code);
    return resp;
}

ApiResult<nlohmann::json> request_json(
    const std::string& url,
    const char* method,
    const std::optional<std::string>& json_body = std::nullopt) {
    const auto resp = perform_request(url, method, json_body);
    if (!resp.transport_error.empty()) {
        return ApiResult<nlohmann::json>::failure(0, resp.transport_error);
    }
    if (resp.status_code < 200 || resp.status_code >= 300) {
        return ApiResult<nlohmann::json>::failure(
            resp.status_code, extract_http_error_message(resp.status_code, resp.body));
    }
    auto parsed = nlohmann::json::parse(resp.body, nullptr, false);
    if (parsed.is_discarded()) {
        return ApiResult<nlohmann::json>::failure(resp.status_code, "Backend returned invalid JSON.");
    }
    return ApiResult<nlohmann::json>::success(std::move(parsed));
}

EmptyResult request_empty(
    const std::string& url,
    const char* method,
    const std::optional<std::string>& json_body = std::nullopt) {
    const auto resp = perform_request(url, method, json_body);
    if (!resp.transport_error.empty()) {
        return EmptyResult::failure(0, resp.transport_error);
    }
    if (resp.status_code < 200 || resp.status_code >= 300) {
        return EmptyResult::failure(
            resp.status_code, extract_http_error_message(resp.status_code, resp.body));
    }
    return EmptyResult::success();
}

struct ChatStreamContext {
    CURL* curl = nullptr;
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
        : curl(handle), parser(std::move(on_event)), cancel_flag(cancel) {}
};

std::size_t chat_stream_write_callback(
    char* ptr,
    std::size_t size,
    std::size_t nmemb,
    void* userdata) {
    const std::size_t total = size * nmemb;
    auto* ctx = static_cast<ChatStreamContext*>(userdata);

    if (ctx->cancel_flag && ctx->cancel_flag->load(std::memory_order_acquire)) {
        ctx->cancelled = true;
        return 0;
    }

    if (ctx->http_code == 0 && ctx->curl) {
        long code = 0;
        curl_easy_getinfo(ctx->curl, CURLINFO_RESPONSE_CODE, &code);
        ctx->http_code = static_cast<int>(code);
        ctx->saw_non_2xx = (ctx->http_code < 200 || ctx->http_code >= 300);
    }

    if (ctx->saw_non_2xx) {
        ctx->error_body.append(ptr, total);
        return total;
    }

    ctx->parser.feed(std::string_view(ptr, total));

    if (ctx->cancel_flag && ctx->cancel_flag->load(std::memory_order_acquire)) {
        ctx->cancelled = true;
        return 0;
    }
    return total;
}

int chat_stream_xferinfo_callback(
    void* clientp,
    curl_off_t /*dltotal*/,
    curl_off_t /*dlnow*/,
    curl_off_t /*ultotal*/,
    curl_off_t /*ulnow*/) {
    auto* ctx = static_cast<ChatStreamContext*>(clientp);
    if (ctx->cancel_flag && ctx->cancel_flag->load(std::memory_order_acquire)) {
        ctx->cancelled = true;
        return 1;
    }
    return 0;
}

std::string project_url(const std::string& base_url, const std::string& project_id) {
    return base_url + "/api/projects/" + encode_uri_component(project_id);
}

}  // namespace

std::string resolve_api_base_url() {
    if (const char* env = std::getenv("COWRITER_API_BASE_URL"); env && *env != '\0') {
        std::string url = trim_copy(env);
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
    auto res = request_json(base_url_ + "/api/projects", "GET");
    if (!res.ok()) {
        return ApiResult<std::vector<Project>>::failure(res.error->status_code, res.error->message);
    }
    if (!res.value->is_array()) {
        return ApiResult<std::vector<Project>>::failure(
            502, "Backend returned an invalid project list.");
    }
    return ApiResult<std::vector<Project>>::success(normalize::normalize_projects(*res.value));
}

ApiResult<Project> CowriterApi::create_project(const CreateProjectInput& input) const {
    nlohmann::json body = {
        {"name", input.name},
        {"description", input.settings ? settings_to_json(*input.settings) : nlohmann::json(nullptr)},
        {"path", input.path ? nlohmann::json(*input.path) : nlohmann::json(nullptr)},
    };
    auto res = request_json(base_url_ + "/api/projects", "POST", body.dump());
    if (!res.ok()) {
        return ApiResult<Project>::failure(res.error->status_code, res.error->message);
    }
    if (!res.value->is_object()) {
        return ApiResult<Project>::failure(502, "Backend returned an invalid project.");
    }
    return ApiResult<Project>::success(normalize::normalize_project(*res.value));
}

ApiResult<Project> CowriterApi::update_project(
    const std::string& project_id,
    const ProjectUpdate& update) const {
    nlohmann::json body = nlohmann::json::object();
    if (update.title.has_value()) {
        body["name"] = *update.title;
    }
    if (update.settings.has_value()) {
        body["description"] = settings_to_json(*update.settings);
    }
    if (update.prompt_overrides.has_value()) {
        body["prompt_overrides"] = *update.prompt_overrides;
    }
    if (update.path.has_value()) {
        body["path"] = *update.path;
    }
    auto res = request_json(project_url(base_url_, project_id), "PUT", body.dump());
    if (!res.ok()) {
        return ApiResult<Project>::failure(res.error->status_code, res.error->message);
    }
    if (!res.value->is_object()) {
        return ApiResult<Project>::failure(502, "Backend returned an invalid project.");
    }
    return ApiResult<Project>::success(normalize::normalize_project(*res.value));
}

EmptyResult CowriterApi::mark_project_opened(const std::string& project_id) const {
    return request_empty(project_url(base_url_, project_id) + "/open", "POST");
}

EmptyResult CowriterApi::delete_conversation(const std::string& project_id) const {
    return request_empty(project_url(base_url_, project_id) + "/conversation", "DELETE");
}

ApiResult<ConversationStats> CowriterApi::get_conversation_stats(
    const std::string& project_id) const {
    auto res = request_json(project_url(base_url_, project_id) + "/conversation/stats", "GET");
    if (!res.ok()) {
        return ApiResult<ConversationStats>::failure(res.error->status_code, res.error->message);
    }
    if (!res.value->is_object()) {
        return ApiResult<ConversationStats>::failure(
            502, "Backend returned invalid conversation statistics.");
    }
    return ApiResult<ConversationStats>::success(
        normalize::normalize_conversation_stats(*res.value));
}

EmptyResult CowriterApi::stream_chat(
    const ChatRequest& request,
    const std::function<void(const ChatStreamEvent&)>& on_event,
    const std::atomic<bool>* cancel_flag) const {
    if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
        return EmptyResult::failure(499, "Chat stream cancelled.");
    }

    nlohmann::json body = nlohmann::json::object();
    if (auto pid = try_parse_strict_int64(request.project_id)) {
        body["project_id"] = *pid;
    } else if (!request.project_id.empty()) {
        body["project_id"] = request.project_id;
    } else {
        body["project_id"] = nullptr;
    }
    body["connection_id"] = request.connection_id;
    body["provider"] = request.provider;
    body["model"] = request.model;
    body["message"] = request.message;
    body["title"] =
        request.project_title ? nlohmann::json(*request.project_title) : nlohmann::json(nullptr);
    body["description"] = request.project_description
                              ? nlohmann::json(*request.project_description)
                              : nlohmann::json(nullptr);
    body["system_prompt"] =
        request.system_prompt ? nlohmann::json(*request.system_prompt) : nlohmann::json(nullptr);

    nlohmann::json history = nlohmann::json::array();
    for (const auto& item : request.history) {
        history.push_back({
            {"role", item.role == Role::User ? "user" : "assistant"},
            {"content", item.content},
        });
    }
    body["history"] = std::move(history);
    const std::string payload = body.dump();

    CurlHandle curl;
    if (!curl.ptr) {
        return EmptyResult::failure(0, "Failed to initialize HTTP client.");
    }

    char errbuf[CURL_ERROR_SIZE] = {};
    CurlSlist headers;
    headers.append("Content-Type: application/json");
    headers.append("Accept: application/x-ndjson, application/json");
    headers.append("Expect:");

    ChatStreamContext ctx(curl.ptr, on_event, cancel_flag);
    const std::string url = base_url_ + "/api/chat";

    curl_easy_setopt(curl.ptr, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.ptr, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.ptr, CURLOPT_CONNECTTIMEOUT, kConnectTimeoutSeconds);
    curl_easy_setopt(curl.ptr, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(curl.ptr, CURLOPT_POST, 1L);
    curl_easy_setopt(curl.ptr, CURLOPT_POSTFIELDS, payload.c_str());
    curl_easy_setopt(
        curl.ptr,
        CURLOPT_POSTFIELDSIZE_LARGE,
        static_cast<curl_off_t>(payload.size()));
    curl_easy_setopt(curl.ptr, CURLOPT_HTTPHEADER, headers.ptr);
    curl_easy_setopt(curl.ptr, CURLOPT_WRITEFUNCTION, chat_stream_write_callback);
    curl_easy_setopt(curl.ptr, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl.ptr, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.ptr, CURLOPT_XFERINFOFUNCTION, chat_stream_xferinfo_callback);
    curl_easy_setopt(curl.ptr, CURLOPT_XFERINFODATA, &ctx);

    const CURLcode rc = curl_easy_perform(curl.ptr);
    if (ctx.cancelled ||
        (cancel_flag && cancel_flag->load(std::memory_order_acquire) &&
         (rc == CURLE_ABORTED_BY_CALLBACK || rc == CURLE_WRITE_ERROR))) {
        return EmptyResult::failure(499, "Chat stream cancelled.");
    }

    if (rc != CURLE_OK) {
        const std::string msg =
            (errbuf[0] != '\0') ? std::string(errbuf) : std::string(curl_easy_strerror(rc));
        return EmptyResult::failure(0, msg);
    }

    long http_code = 0;
    curl_easy_getinfo(curl.ptr, CURLINFO_RESPONSE_CODE, &http_code);
    const int status = static_cast<int>(http_code);
    if (status < 200 || status >= 300) {
        return EmptyResult::failure(status, extract_http_error_message(status, ctx.error_body));
    }

    ctx.parser.finish();
    return EmptyResult::success();
}

ApiResult<std::vector<ProjectDocument>> CowriterApi::list_documents(
    const std::string& project_id) const {
    auto res = request_json(project_url(base_url_, project_id) + "/documents", "GET");
    if (!res.ok()) {
        return ApiResult<std::vector<ProjectDocument>>::failure(
            res.error->status_code, res.error->message);
    }
    if (!res.value->is_array()) {
        return ApiResult<std::vector<ProjectDocument>>::failure(
            502, "Backend returned an invalid document list.");
    }
    return ApiResult<std::vector<ProjectDocument>>::success(
        normalize::normalize_documents(*res.value));
}

ApiResult<ProjectDocument> CowriterApi::upload_document(
    const std::string& project_id,
    const std::string& file_path) const {
    std::error_code ec;
    const std::filesystem::path fs_path(file_path);
    if (!std::filesystem::exists(fs_path, ec) || !std::filesystem::is_regular_file(fs_path, ec)) {
        return ApiResult<ProjectDocument>::failure(
            400, "Document file does not exist: " + file_path);
    }
    {
        std::ifstream probe(fs_path, std::ios::binary);
        if (!probe.is_open()) {
            return ApiResult<ProjectDocument>::failure(
                400, "Document file could not be opened: " + file_path);
        }
    }

    CurlHandle curl;
    if (!curl.ptr) {
        return ApiResult<ProjectDocument>::failure(0, "Failed to initialize HTTP client.");
    }

    CurlMime mime(curl.ptr);
    if (!mime.ptr) {
        return ApiResult<ProjectDocument>::failure(0, "Failed to initialize multipart upload.");
    }

    curl_mimepart* part = curl_mime_addpart(mime.ptr);
    if (!part) {
        return ApiResult<ProjectDocument>::failure(0, "Failed to construct multipart payload.");
    }

    const std::string safe_name = sanitize_upload_filename(fs_path.filename().string());
    curl_mime_name(part, "file");
    if (curl_mime_filedata(part, file_path.c_str()) != CURLE_OK) {
        return ApiResult<ProjectDocument>::failure(
            400, "Failed to attach document file: " + file_path);
    }
    curl_mime_filename(part, safe_name.c_str());

    char errbuf[CURL_ERROR_SIZE] = {};
    std::string response_body;
    CurlSlist headers;
    headers.append("Accept: application/json");
    headers.append("Expect:");

    const std::string url = project_url(base_url_, project_id) + "/documents";
    curl_easy_setopt(curl.ptr, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.ptr, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.ptr, CURLOPT_CONNECTTIMEOUT, kConnectTimeoutSeconds);
    curl_easy_setopt(curl.ptr, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(curl.ptr, CURLOPT_HTTPHEADER, headers.ptr);
    curl_easy_setopt(curl.ptr, CURLOPT_MIMEPOST, mime.ptr);
    curl_easy_setopt(curl.ptr, CURLOPT_WRITEFUNCTION, string_write_callback);
    curl_easy_setopt(curl.ptr, CURLOPT_WRITEDATA, &response_body);

    const CURLcode rc = curl_easy_perform(curl.ptr);
    if (rc != CURLE_OK) {
        const std::string msg =
            (errbuf[0] != '\0') ? std::string(errbuf) : std::string(curl_easy_strerror(rc));
        return ApiResult<ProjectDocument>::failure(0, msg);
    }

    long http_code = 0;
    curl_easy_getinfo(curl.ptr, CURLINFO_RESPONSE_CODE, &http_code);
    const int status = static_cast<int>(http_code);
    if (status < 200 || status >= 300) {
        return ApiResult<ProjectDocument>::failure(
            status, extract_http_error_message(status, response_body));
    }

    const auto parsed = nlohmann::json::parse(response_body, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        return ApiResult<ProjectDocument>::failure(status, "Backend returned an invalid document.");
    }
    return ApiResult<ProjectDocument>::success(normalize::normalize_document(parsed));
}

ApiResult<std::vector<Memory>> CowriterApi::list_memories(const std::string& project_id) const {
    auto res = request_json(project_url(base_url_, project_id) + "/memories", "GET");
    if (!res.ok()) {
        return ApiResult<std::vector<Memory>>::failure(res.error->status_code, res.error->message);
    }
    if (!res.value->is_array()) {
        return ApiResult<std::vector<Memory>>::failure(
            502, "Backend returned an invalid memory list.");
    }
    return ApiResult<std::vector<Memory>>::success(normalize::normalize_memories(*res.value));
}

ApiResult<std::vector<SupportedProvider>> CowriterApi::list_supported_providers() const {
    auto res = request_json(base_url_ + "/api/providers/", "GET");
    if (!res.ok()) {
        return ApiResult<std::vector<SupportedProvider>>::failure(
            res.error->status_code, res.error->message);
    }
    if (!res.value->is_array()) {
        return ApiResult<std::vector<SupportedProvider>>::failure(
            502, "Backend returned an invalid provider list.");
    }
    return ApiResult<std::vector<SupportedProvider>>::success(
        normalize::normalize_supported_providers(*res.value));
}

ApiResult<std::vector<ProviderConnection>> CowriterApi::list_connections() const {
    auto res = request_json(base_url_ + "/api/provider-connections/", "GET");
    if (!res.ok()) {
        return ApiResult<std::vector<ProviderConnection>>::failure(
            res.error->status_code, res.error->message);
    }
    if (!res.value->is_array()) {
        return ApiResult<std::vector<ProviderConnection>>::failure(
            502, "Backend returned an invalid provider connection list.");
    }
    return ApiResult<std::vector<ProviderConnection>>::success(
        normalize::normalize_connections(*res.value));
}

ApiResult<std::vector<ProviderModel>> CowriterApi::list_models(std::int64_t connection_id) const {
    const std::string url =
        base_url_ + "/api/provider-connections/" + std::to_string(connection_id) + "/models";
    auto res = request_json(url, "GET");
    if (!res.ok()) {
        return ApiResult<std::vector<ProviderModel>>::failure(
            res.error->status_code, res.error->message);
    }
    const bool valid_shape =
        res.value->is_array() ||
        (res.value->is_object() && res.value->contains("models") && (*res.value)["models"].is_array());
    if (!valid_shape) {
        return ApiResult<std::vector<ProviderModel>>::failure(
            502, "Backend returned an invalid provider model list.");
    }
    return ApiResult<std::vector<ProviderModel>>::success(normalize::normalize_models(*res.value));
}

ApiResult<ConnectResult> CowriterApi::connect_provider(const ConnectProviderInput& input) const {
    nlohmann::json body = {
        {"auth_method", auth_method_wire(input.auth_method)},
        {"api_key", input.api_key ? nlohmann::json(*input.api_key) : nlohmann::json(nullptr)},
        {"account_label",
         input.account_label ? nlohmann::json(*input.account_label) : nlohmann::json(nullptr)},
        {"server_url",
         input.server_url ? nlohmann::json(*input.server_url) : nlohmann::json(nullptr)},
    };
    const std::string url =
        base_url_ + "/api/providers/" + encode_uri_component(input.provider_id) + "/connect";
    auto res = request_json(url, "POST", body.dump());
    if (!res.ok()) {
        return ApiResult<ConnectResult>::failure(res.error->status_code, res.error->message);
    }
    auto normalized = normalize::normalize_connect_result(*res.value);
    if (!normalized.connected.has_value() && !normalized.authorize.has_value()) {
        return ApiResult<ConnectResult>::failure(502, "Backend returned an invalid connect response.");
    }
    return ApiResult<ConnectResult>::success(std::move(normalized));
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
    auto res = request_json(url, "GET");
    if (!res.ok()) {
        return ApiResult<OAuthConnectionStatus>::failure(
            res.error->status_code, res.error->message);
    }
    if (!res.value->is_object()) {
        return ApiResult<OAuthConnectionStatus>::failure(
            502, "Backend returned an invalid OAuth status.");
    }
    return ApiResult<OAuthConnectionStatus>::success(normalize::normalize_oauth_status(*res.value));
}

}  // namespace cowriter
