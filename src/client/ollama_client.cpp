#include "client/ollama_client.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace edu_schedule {

namespace {

// Base64 đổi mỗi nhóm 3 byte thành 4 ký tự để gửi ảnh bên trong JSON.
std::string base64_encode(const std::vector<uint8_t>& data)
{
    const std::size_t len = data.size();
    static constexpr std::string_view kAlphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

    std::string out;
    out.reserve(((len + 2) / 3) * 4); // Pre-allocate chính xác

    for (std::size_t i = 0; i < len; i += 3) {
        const uint8_t b0 =               data[i];
        const uint8_t b1 = (i+1 < len) ? data[i+1] : uint8_t{0};
        const uint8_t b2 = (i+2 < len) ? data[i+2] : uint8_t{0};

        out += kAlphabet[ (b0 >> 2) & 0x3F ];
        out += kAlphabet[ ((b0 & 0x03) << 4) | ((b1 >> 4) & 0x0F) ];
        out += (i+1 < len) ? kAlphabet[ ((b1 & 0x0F) << 2) | ((b2 >> 6) & 0x03) ] : '=';
        out += (i+2 < len) ? kAlphabet[ b2 & 0x3F ] : '=';
    }
    return out;
}

std::string read_env_trimmed(const char* name)
{
    const char* raw = std::getenv(name);
    if (!raw) return {};
    std::string_view view(raw);
    const auto first = view.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const auto last = view.find_last_not_of(" \t\r\n");
    return std::string(view.substr(first, last - first + 1));
}

std::expected<std::string, std::string>
validate_ca_file(const std::string& candidate, std::string_view source_label)
{
    std::error_code ec;
    const std::filesystem::path path(candidate);
    if (!std::filesystem::exists(path, ec) || ec) {
        return std::unexpected(
            "CA bundle khong ton tai (" + std::string(source_label) + "): " + candidate);
    }
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return std::unexpected(
            "CA bundle khong phai tep thong thuong (" + std::string(source_label) + "): " + candidate);
    }
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open() || ifs.peek() == std::ifstream::traits_type::eof()) {
        return std::unexpected(
            "Khong doc duoc hoac tep CA bundle rong (" + std::string(source_label) + "): " + candidate);
    }
    return path.string();
}

bool is_supported_ollama_backend(std::string_view backend) noexcept
{
    return backend == "local_ollama" || backend == "kaggle_remote" || backend == "ollama";
}

bool has_valid_http_endpoint(std::string_view url) noexcept
{
    std::string_view rest;
    if (url.starts_with("http://")) {
        rest = url.substr(7);
    } else if (url.starts_with("https://")) {
        rest = url.substr(8);
    } else {
        return false;
    }
    if (rest.empty()) {
        return false;
    }
    for (unsigned char ch : url) {
        if (std::isspace(ch) || std::iscntrl(ch)) {
            return false;
        }
    }
    const auto delim = rest.find_first_of("/?#");
    const std::string_view authority = (delim == std::string_view::npos) ? rest : rest.substr(0, delim);
    return !authority.empty();
}

constexpr std::size_t kMaxImageBytes    = 32ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaxResponseBytes = 32ULL * 1024ULL * 1024ULL;
constexpr std::size_t kMaxNativeCalls   = 64;

bool is_valid_tool_name(std::string_view name) noexcept
{
    if (name.empty() || name.size() > 128) return false;
    const auto is_start = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    };
    if (!is_start(name.front())) return false;
    return std::all_of(name.begin(), name.end(), [&](char c) {
        return is_start(c) || (c >= '0' && c <= '9') || c == '.' || c == '-';
    });
}

// Kiểm tra JSON Schema tự chứa theo hợp đồng Strata Bridge (Cell 07):
// không cho phép $ref, $dynamicRef hoặc $recursiveRef.
bool is_self_contained_schema(const nlohmann::json& node) noexcept
{
    if (node.is_array()) {
        for (const auto& item : node) {
            if (!is_self_contained_schema(item)) return false;
        }
        return true;
    }
    if (node.is_object()) {
        for (auto it = node.begin(); it != node.end(); ++it) {
            if (it.key() == "$ref" || it.key() == "$dynamicRef" || it.key() == "$recursiveRef") {
                return false;
            }
            if (!is_self_contained_schema(it.value())) return false;
        }
        return true;
    }
    return true;
}

} // anonymous namespace

std::expected<void, LLMError> validate_llm_config(const LLMConfig& cfg)
{
    const auto fail = [](std::string message) -> std::expected<void, LLMError> {
        return std::unexpected(LLMError{LLMErrorType::InvalidRequest, std::move(message), 0, 0});
    };

    if (!is_supported_ollama_backend(cfg.backend)) {
        return fail("Backend LLM khong duoc ho tro: '" + cfg.backend +
                    "' (ho tro: local_ollama, kaggle_remote, ollama).");
    }
    if (!has_valid_http_endpoint(cfg.base_url) ||
        cfg.model_name.find_first_not_of(" \t\r\n") == std::string::npos ||
        !std::isfinite(cfg.temperature) ||
        cfg.temperature < 0.0f || cfg.temperature > 2.0f ||
        cfg.timeout_ms <= 0 || cfg.connect_timeout_ms <= 0) {
        return fail("Can URL HTTP(S) co host hop le, model, temperature 0..2 va timeout duong.");
    }
    const bool has_user = !cfg.api_username.empty();
    const bool has_pass = !cfg.api_password.empty();
    if (has_user != has_pass) {
        return fail("Can du ca EDUSCHEDULE_API_USERNAME va EDUSCHEDULE_API_PASSWORD cho HTTP Basic Auth.");
    }
    if (cfg.backend == "kaggle_remote") {
        if (!cfg.base_url.starts_with("https://")) {
            return fail("EDUSCHEDULE_BACKEND=kaggle_remote bat buoc URL HTTPS.");
        }
        if (!cfg.verify_ssl) {
            return fail("Khong cho phep --insecure / tat xac minh TLS khi ket noi kaggle_remote.");
        }
        if (!has_user || !has_pass) {
            return fail("EDUSCHEDULE_BACKEND=kaggle_remote can EDUSCHEDULE_API_USERNAME va EDUSCHEDULE_API_PASSWORD.");
        }
    }
    return {};
}

void apply_env_config(LLMConfig& config, bool has_explicit_url, bool has_explicit_timeout)
{
    if (const std::string backend = read_env_trimmed("EDUSCHEDULE_BACKEND"); !backend.empty()) {
        config.backend = backend;
    }
    if (!has_explicit_url) {
        if (const std::string url = read_env_trimmed("EDUSCHEDULE_API_BASE_URL"); !url.empty()) {
            config.base_url = url;
        }
    }
    if (config.api_username.empty()) {
        if (const std::string user = read_env_trimmed("EDUSCHEDULE_API_USERNAME"); !user.empty()) {
            config.api_username = user;
        }
    }
    if (config.api_password.empty()) {
        if (const std::string pass = read_env_trimmed("EDUSCHEDULE_API_PASSWORD"); !pass.empty()) {
            config.api_password = pass;
        }
    }
    if (config.ca_bundle_path.empty()) {
        if (const std::string ca = read_env_trimmed("CURL_CA_BUNDLE"); !ca.empty()) {
            config.ca_bundle_path = ca;
        } else if (const std::string ssl = read_env_trimmed("SSL_CERT_FILE"); !ssl.empty()) {
            config.ca_bundle_path = ssl;
        }
    }
    // Model 27B trên Kaggle (2x T4) mất ~198s cho cold inference; đặt 600s khớp Cell 6/10.
    if (!has_explicit_timeout && config.backend == "kaggle_remote" && config.timeout_ms < 600000L) {
        config.timeout_ms = 600000L;
    }
}

void apply_env_model(std::string& model_name)
{
    if (model_name.find_first_not_of(" \t\r\n") == std::string::npos) {
        if (const std::string env_model = read_env_trimmed("EDUSCHEDULE_MODEL"); !env_model.empty()) {
            model_name = env_model;
        } else if (const std::string nb_model = read_env_trimmed("MODEL"); !nb_model.empty()) {
            model_name = nb_model;
        }
    }
}

std::optional<std::string>
LLMClient::load_image_as_base64(const std::filesystem::path& path)
{
    std::string ext = path.extension().string();
    for (char& c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (ext != ".png" && ext != ".jpg" && ext != ".jpeg" && ext != ".webp" && ext != ".bmp") {
        return std::nullopt; // Định dạng không được hỗ trợ
    }

    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return std::nullopt;
    }

    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        return std::nullopt;
    }

    const auto length = ifs.tellg();
    if (length <= 0 || static_cast<std::size_t>(length) > kMaxImageBytes) {
        return std::nullopt;
    }
    const auto file_size = static_cast<std::size_t>(length);

    ifs.seekg(0, std::ios::beg);
    std::vector<uint8_t> buffer(file_size);

    // Dùng reinterpret_cast để đọc vào uint8_t buffer
    if (!ifs.read(reinterpret_cast<char*>(buffer.data()),
                  static_cast<std::streamsize>(file_size))) {
        return std::nullopt;
    }

    return base64_encode(buffer);
}

std::pair<std::vector<std::string>, std::vector<std::filesystem::path>>
LLMClient::load_images_as_base64(const std::vector<std::filesystem::path>& paths)
{
    std::vector<std::string>           successes;
    std::vector<std::filesystem::path> failures;

    successes.reserve(paths.size());

    for (const auto& p : paths) {
        if (auto b64 = load_image_as_base64(p)) {
            successes.push_back(std::move(*b64));
        } else {
            failures.push_back(p);
        }
    }
    return { std::move(successes), std::move(failures) };
}

OllamaClient::OllamaClient()
    : OllamaClient(LLMConfig{}) // Delegate đến constructor có config
{}

OllamaClient::OllamaClient(LLMConfig config)
    : m_config(std::move(config))
    , m_curl(curl_easy_init())       // CurlHandle = unique_ptr<CURL, CurlEasyDeleter>
{
    if (!m_curl) {
        throw std::runtime_error(
            "[OllamaClient] curl_easy_init() thất bại — libcurl không khởi tạo được. "
            "Hãy đảm bảo CurlGlobalGuard được khởi tạo trước OllamaClient.");
    }
}

void OllamaClient::set_config(const LLMConfig& config)
{
    m_config = config;
    m_cached_capabilities.reset();
    m_cached_cap_key.clear();
}

void OllamaClient::set_basic_auth(std::string username, std::string password)
{
    if (!m_config.base_url.starts_with("https://") || !m_config.verify_ssl ||
        m_config.base_url.find_first_of("@?#") != std::string::npos ||
        username.empty() || username.contains(':') || password.empty()) {
        throw std::invalid_argument("Basic Auth requires verified HTTPS and valid credentials");
    }
    m_config.api_username = std::move(username);
    m_config.api_password = std::move(password);
    m_config.follow_redirect = false;
}

void OllamaClient::use_kaggle_environment()
{
    const char* url = std::getenv("EDUSCHEDULE_API_BASE_URL");
    const char* password = std::getenv("EDUSCHEDULE_API_PASSWORD");
    const char* user = std::getenv("EDUSCHEDULE_API_USERNAME");
    if (!url || !*url || !password || !*password) {
        throw std::invalid_argument("--kaggle requires EDUSCHEDULE_API_BASE_URL and EDUSCHEDULE_API_PASSWORD");
    }
    std::string base(url);
    while (base.ends_with('/')) base.pop_back();
    constexpr std::string_view scheme = "https://";
    if (!base.starts_with(scheme) || base.size() == scheme.size() ||
        base.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-",
                               scheme.size()) != std::string::npos) {
        throw std::invalid_argument("--kaggle requires an HTTPS origin without credentials or path");
    }
    m_config.backend = "kaggle_remote";
    m_config.base_url = std::move(base);
    m_config.think = false;
    m_config.follow_redirect = false;
    set_basic_auth((user && *user) ? std::string(user) : std::string("eduschedule"), password);
    m_cached_capabilities.reset();
    m_cached_cap_key.clear();
}

void OllamaClient::set_json_mode(bool enabled)
{
    m_config.response_format = enabled ? std::optional<std::string>{"json"} : std::nullopt;
}

const LLMConfig& OllamaClient::get_config() const noexcept
{
    return m_config;
}

std::expected<std::string, std::string>
OllamaClient::resolve_ca_bundle(std::string_view configured_path)
{
    if (!configured_path.empty()) {
        const auto first = configured_path.find_first_not_of(" \t\r\n");
        if (first != std::string_view::npos) {
            const auto last = configured_path.find_last_not_of(" \t\r\n");
            const std::string trimmed(configured_path.substr(first, last - first + 1));
            return validate_ca_file(trimmed, "LLMConfig::ca_bundle_path");
        }
    }
    if (const std::string env_curl_ca = read_env_trimmed("CURL_CA_BUNDLE"); !env_curl_ca.empty()) {
        return validate_ca_file(env_curl_ca, "CURL_CA_BUNDLE");
    }
    if (const std::string env_ssl_ca = read_env_trimmed("SSL_CERT_FILE"); !env_ssl_ca.empty()) {
        return validate_ca_file(env_ssl_ca, "SSL_CERT_FILE");
    }
    return std::string{};
}

std::string OllamaClient::default_libcurl_cainfo()
{
    const curl_version_info_data* info = curl_version_info(CURLVERSION_NOW);
    if (info && info->age >= CURLVERSION_SEVENTH && info->cainfo != nullptr) {
        return info->cainfo;
    }
    return {};
}

std::string OllamaClient::normalized_base_url() const
{
    std::string base = m_config.base_url;
    while (!base.empty() && base.back() == '/') {
        base.pop_back();
    }
    if (base.ends_with("/api/chat")) {
        base.resize(base.size() - std::string_view("/api/chat").size());
    }
    while (!base.empty() && base.back() == '/') {
        base.pop_back();
    }
    return base;
}

std::expected<void, LLMError>
OllamaClient::check_multimodal_capability(const std::vector<ChatMessage>& messages)
{
    const bool has_images = std::any_of(messages.begin(), messages.end(),
        [](const ChatMessage& m) { return m.is_multimodal(); });
    if (!has_images) {
        return {};
    }
    const std::string cache_key = normalized_base_url() + "\n" + m_config.model_name;
    std::optional<ModelCapabilities> caps;
    if (m_cached_capabilities && m_cached_cap_key == cache_key) {
        caps = *m_cached_capabilities;
    } else if (m_config.backend == "kaggle_remote") {
        // Trên kaggle_remote (Strata/Ollama bridge), /api/show luôn có mặt; kiểm tra trước khi tải ảnh lên.
        if (auto probed = query_capabilities()) {
            caps = *probed;
        }
    }
    if (caps && caps->probed && !caps->capabilities.empty() && !caps->supports_vision()) {
        return std::unexpected(LLMError{
            LLMErrorType::InvalidRequest,
            "Capability error: model/backend '" + m_config.model_name +
                "' does not support vision (capabilities exclude 'vision'). "
                "Do not send images to a vision-disabled provider; use a vision-capable model "
                "such as moondream or enable vision on the backend.",
            0, 0});
    }
    return {};
}

LLMResult OllamaClient::chat(const std::vector<ChatMessage>& messages)
{
    if (!m_curl) {
        return make_error(LLMErrorType::NetworkError,
                          "OllamaClient handle is null (moved-from instance).");
    }
    if (messages.empty()) {
        return make_error(LLMErrorType::InvalidRequest,
                          "messages vector is empty — không có gì để gửi.");
    }

    // Kiểm tra trước khi gửi, tránh lỗi cấu hình hoặc thiếu Basic Auth bị nhầm thành lỗi server.
    if (const auto cfg_check = validate_llm_config(m_config); !cfg_check) {
        return std::unexpected(cfg_check.error());
    }

    // Kiểm tra capability vision nếu tin nhắn có ảnh (bảo vệ backend vision=off như Qwen4 Strata).
    if (const auto vis_check = check_multimodal_capability(messages); !vis_check) {
        return std::unexpected(vis_check.error());
    }

    // Ba việc chính: tạo JSON, gửi HTTP, đọc JSON trả về.
    try {
        const nlohmann::json payload = build_payload(messages);

        const std::string url  = normalized_base_url() + "/api/chat";
        const std::string body = payload.dump(); // compact JSON string

        const auto t_start = std::chrono::steady_clock::now();

        HttpResult result = http_post(url, body);

        const auto t_end     = std::chrono::steady_clock::now();
        const long long latency_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(t_end - t_start).count();

        return parse_ollama_response(result, latency_ms);
    } catch (const nlohmann::json::exception& error) {
        return make_error(LLMErrorType::MalformedJson, error.what());
    } catch (const std::invalid_argument& error) {
        return make_error(LLMErrorType::InvalidRequest, error.what());
    } catch (const std::runtime_error& error) {
        return make_error(LLMErrorType::NetworkError, error.what());
    } catch (const std::exception& error) {
        return make_error(LLMErrorType::NetworkError, error.what());
    }
}

nlohmann::json OllamaClient::build_payload(
    const std::vector<ChatMessage>& messages) const
{
    nlohmann::json j;
    j["model"]  = m_config.model_name;
    j["stream"] = false; // Chế độ non-streaming → nhận một JSON object duy nhất
    if (m_config.think.has_value()) j["think"] = *m_config.think;

    // Structured output: format="json" hoặc JSON Schema tự chứa (không $ref/$dynamicRef/$recursiveRef).
    if (m_config.response_format.has_value() && !m_config.response_format->empty()) {
        if (*m_config.response_format == "json") {
            j["format"] = "json";
        } else {
            auto schema = nlohmann::json::parse(*m_config.response_format, nullptr, false);
            if (schema.is_discarded() || !schema.is_object()) {
                throw std::invalid_argument("response_format must be 'json' or a valid JSON Schema object.");
            }
            if (!is_self_contained_schema(schema)) {
                throw std::invalid_argument("JSON Schema must be self-contained (no $ref/$dynamicRef/$recursiveRef).");
            }
            j["format"] = std::move(schema);
        }
    }

    // Tùy chọn inference (options block)
    nlohmann::json options;
    if (m_config.temperature >= 0.0f) {
        options["temperature"] = m_config.temperature;
    }
    if (m_config.max_tokens > 0) {
        options["num_predict"] = m_config.max_tokens;
    }
    if (!options.empty()) {
        j["options"] = std::move(options);
    }

    // Danh sách tin nhắn (hỗ trợ text, multimodal images, native tool_calls và role="tool")
    nlohmann::json jmsgs = nlohmann::json::array();
    for (const auto& msg : messages) {
        nlohmann::json jmsg;
        jmsg["role"]    = msg.role;
        jmsg["content"] = msg.content;

        // Chỉ thêm trường "images" khi có ảnh (multimodal)
        if (!msg.base64_images.empty()) {
            jmsg["images"] = msg.base64_images;
        }
        // Tin nhắn assistant mang native tool_calls
        if (!msg.tool_calls.empty()) {
            nlohmann::json jcalls = nlohmann::json::array();
            for (const auto& call : msg.tool_calls) {
                auto args = nlohmann::json::parse(call.arguments, nullptr, false);
                if (args.is_discarded() || !args.is_object()) {
                    throw std::invalid_argument("Assistant tool_call arguments must be a valid JSON object: " + call.name);
                }
                nlohmann::json jcall = {
                    {"type", "function"},
                    {"function", {{"name", call.name}, {"arguments", std::move(args)}}}
                };
                if (!call.id.empty()) {
                    jcall["id"] = call.id;
                }
                jcalls.push_back(std::move(jcall));
            }
            jmsg["tool_calls"] = std::move(jcalls);
        }
        // Tin nhắn kết quả tool (role="tool") theo hợp đồng Strata Bridge messages_of()
        if (msg.role == "tool") {
            if (!msg.tool_call_id.empty()) {
                jmsg["tool_call_id"] = msg.tool_call_id;
            }
            if (!msg.tool_name.empty()) {
                jmsg["tool_name"] = msg.tool_name;
            }
        }
        jmsgs.push_back(std::move(jmsg));
    }
    j["messages"] = std::move(jmsgs);

    return j;
}

size_t OllamaClient::write_callback(
    char*   ptr,
    size_t  size,
    size_t  nmemb,
    void*   userdata) noexcept
{
    if (!ptr || !userdata) {
        return 0;
    }
    if (size != 0 && nmemb > std::numeric_limits<size_t>::max() / size) {
        return 0;
    }
    const size_t total = size * nmemb;
    auto* buf = static_cast<std::string*>(userdata);
    if (total > kMaxResponseBytes || buf->size() > kMaxResponseBytes - total) {
        return 0; // Tránh cấp phát quá 32 MiB từ stream HTTP bất thường.
    }
    // Không để exception đi qua callback của thư viện C.
    try {
        buf->append(ptr, total);
    } catch (...) {
        return 0; // curl sẽ báo lỗi ghi dữ liệu.
    }
    return total; // Phải trả về đúng số bytes, khác → curl báo CURLE_WRITE_ERROR
}

CurlSlist OllamaClient::build_headers() const
{
    CurlSlist headers;
    for (const char* text : {"Content-Type: application/json", "Accept: application/json",
                             "ngrok-skip-browser-warning: true", "User-Agent: EduSchedule-Agent/1.0"}) {
        // append trả về đầu danh sách. Giữ danh sách cũ nếu cấp phát thất bại.
        curl_slist* updated = curl_slist_append(headers.get(), text);
        if (!updated) throw std::runtime_error("Khong tao duoc HTTP header.");
        headers.release();
        headers.reset(updated);
    }
    return headers;
}

void OllamaClient::configure_common_curl_options(
    CURL* curl,
    const std::string& url,
    std::string& ca_bundle_storage,
    std::string& response_buffer,
    const CurlSlist& headers) const
{
    curl_easy_reset(curl);
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());

    // Timeout (ms)
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS,        m_config.timeout_ms);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, m_config.connect_timeout_ms);

    // Xác minh HTTPS của server, bao gồm địa chỉ ngrok.
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, m_config.verify_ssl ? 1L : 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, m_config.verify_ssl ? 2L : 0L);
    if (m_config.verify_ssl && url.starts_with("https://")) {
        auto resolved_ca = resolve_ca_bundle(m_config.ca_bundle_path);
        if (!resolved_ca) {
            throw std::runtime_error(resolved_ca.error());
        }
        if (!resolved_ca->empty()) {
            ca_bundle_storage = std::move(*resolved_ca);
            curl_easy_setopt(curl, CURLOPT_CAINFO, ca_bundle_storage.c_str());
        }
    }

    // HTTP Basic Authentication qua libcurl (không hard-code, không ghi log mật khẩu).
    curl_easy_setopt(curl, CURLOPT_UNRESTRICTED_AUTH, 0L);
    if (!m_config.api_username.empty() && !m_config.api_password.empty()) {
        curl_easy_setopt(curl, CURLOPT_HTTPAUTH, CURLAUTH_BASIC);
        curl_easy_setopt(curl, CURLOPT_USERNAME, m_config.api_username.c_str());
        curl_easy_setopt(curl, CURLOPT_PASSWORD, m_config.api_password.c_str());
    }

    // Redirect (chặn hạ cấp HTTPS -> HTTP)
    if (m_config.follow_redirect) {
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS,      5L);
        curl_easy_setopt(curl, CURLOPT_POSTREDIR,      CURL_REDIR_POST_ALL);
        if (url.starts_with("https://")) {
            curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
        }
    }

    curl_easy_setopt(curl, CURLOPT_HTTPHEADER,    headers.get());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &OllamaClient::write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA,     &response_buffer);
}

OllamaClient::HttpResult
OllamaClient::http_get(const std::string& url)
{
    HttpResult result;
    std::string response_buffer;
    response_buffer.reserve(1024);

    CURL* curl = m_curl.get();
    if (!curl) {
        throw std::runtime_error("OllamaClient handle is null (moved-from instance).");
    }

    std::string ca_bundle_storage;
    const CurlSlist headers = build_headers();
    configure_common_curl_options(curl, url, ca_bundle_storage, response_buffer, headers);
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);

    result.curl_code = curl_easy_perform(curl);
    if (result.curl_code == CURLE_RECV_ERROR || result.curl_code == CURLE_SEND_ERROR || result.curl_code == CURLE_GOT_NOTHING) {
        response_buffer.clear();
        curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, 1L);
        result.curl_code = curl_easy_perform(curl);
    }
    result.body      = std::move(response_buffer);
    if (result.curl_code == CURLE_OK) {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &result.status_code);
    }
    return result;
}

OllamaClient::HttpResult
OllamaClient::http_post(const std::string& url, const std::string& json_body)
{
    HttpResult result;
    std::string response_buffer;
    response_buffer.reserve(4096); // Tránh realloc nhỏ khi Ollama trả về từng chunk

    CURL* curl = m_curl.get();
    if (!curl) {
        throw std::runtime_error("OllamaClient handle is null (moved-from instance).");
    }

    std::string ca_bundle_storage;
    const CurlSlist headers = build_headers();
    configure_common_curl_options(curl, url, ca_bundle_storage, response_buffer, headers);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS,        json_body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(json_body.size()));

    result.curl_code = curl_easy_perform(curl);
    if (result.curl_code == CURLE_RECV_ERROR || result.curl_code == CURLE_SEND_ERROR || result.curl_code == CURLE_GOT_NOTHING) {
        response_buffer.clear();
        curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, 1L);
        result.curl_code = curl_easy_perform(curl);
    }
    result.body      = std::move(response_buffer);

    if (result.curl_code == CURLE_OK) {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &result.status_code);
    }
    return result;
}

std::expected<ModelCapabilities, LLMError>
OllamaClient::query_capabilities()
{
    if (!m_curl) {
        return std::unexpected(LLMError{LLMErrorType::NetworkError,
            "OllamaClient handle is null (moved-from instance).", 0, 0});
    }
    if (const auto cfg_check = validate_llm_config(m_config); !cfg_check) {
        return std::unexpected(cfg_check.error());
    }
    const std::string base = normalized_base_url();
    const std::string cache_key = base + "\n" + m_config.model_name;
    if (m_cached_capabilities && m_cached_cap_key == cache_key) {
        return *m_cached_capabilities;
    }
    try {
        const nlohmann::json req = {{"model", m_config.model_name}};
        const auto t_start = std::chrono::steady_clock::now();
        const HttpResult result = http_post(base + "/api/show", req.dump());
        const long long latency_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t_start).count();

        if (result.curl_code != CURLE_OK || result.status_code != 200) {
            auto mapped = parse_ollama_response(result, latency_ms);
            return std::unexpected(mapped.error());
        }
        const auto j = nlohmann::json::parse(result.body, nullptr, false);
        if (j.is_discarded() || !j.is_object()) {
            return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                "Malformed JSON response from /api/show.", static_cast<int>(result.status_code), latency_ms});
        }
        ModelCapabilities caps;
        caps.probed = true;
        caps.model = (j.contains("model") && j["model"].is_string())
            ? j["model"].get<std::string>() : m_config.model_name;
        if (j.contains("provider") && j["provider"].is_string()) {
            caps.provider = j["provider"].get<std::string>();
        }
        if (j.contains("upstream_model") && j["upstream_model"].is_string()) {
            caps.upstream_model = j["upstream_model"].get<std::string>();
        }
        if (j.contains("capabilities") && j["capabilities"].is_array()) {
            for (const auto& item : j["capabilities"]) {
                if (item.is_string()) caps.capabilities.push_back(item.get<std::string>());
            }
        }
        if (j.contains("model_info") && j["model_info"].is_object()) {
            const auto& info = j["model_info"];
            if (info.contains("context_length") && info["context_length"].is_number_integer()) {
                caps.context_length = info["context_length"].get<int>();
            } else {
                // Tương thích Ollama native (vd "qwen3.context_length", "llama.context_length").
                for (auto it = info.begin(); it != info.end(); ++it) {
                    if (it.key().ends_with(".context_length") && it.value().is_number_integer()) {
                        caps.context_length = it.value().get<int>();
                        break;
                    }
                }
            }
        }
        m_cached_capabilities = caps;
        m_cached_cap_key = cache_key;
        return caps;
    } catch (const std::exception& error) {
        return std::unexpected(LLMError{LLMErrorType::NetworkError, error.what(), 0, 0});
    }
}

std::expected<std::vector<ModelSummary>, LLMError>
OllamaClient::fetch_model_list(std::string_view endpoint_path)
{
    if (!m_curl) {
        return std::unexpected(LLMError{LLMErrorType::NetworkError,
            "OllamaClient handle is null (moved-from instance).", 0, 0});
    }
    if (const auto cfg_check = validate_llm_config(m_config); !cfg_check) {
        return std::unexpected(cfg_check.error());
    }
    try {
        const std::string url = normalized_base_url() + std::string(endpoint_path);
        const auto t_start = std::chrono::steady_clock::now();
        const HttpResult result = http_get(url);
        const long long latency_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t_start).count();

        if (result.curl_code != CURLE_OK || result.status_code != 200) {
            auto mapped = parse_ollama_response(result, latency_ms);
            return std::unexpected(mapped.error());
        }
        const auto j = nlohmann::json::parse(result.body, nullptr, false);
        if (j.is_discarded() || !j.is_object() || !j.contains("models") || !j["models"].is_array()) {
            return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                "Expected {\"models\": [...]} from " + std::string(endpoint_path),
                static_cast<int>(result.status_code), latency_ms});
        }
        std::vector<ModelSummary> out;
        for (const auto& item : j["models"]) {
            if (!item.is_object()) continue;
            ModelSummary summary;
            if (item.contains("name") && item["name"].is_string()) {
                summary.name = item["name"].get<std::string>();
            }
            if (item.contains("model") && item["model"].is_string()) {
                summary.model = item["model"].get<std::string>();
            } else {
                summary.model = summary.name;
            }
            if (item.contains("context_length") && item["context_length"].is_number_integer()) {
                summary.context_length = item["context_length"].get<int>();
            }
            out.push_back(std::move(summary));
        }
        return out;
    } catch (const std::exception& error) {
        return std::unexpected(LLMError{LLMErrorType::NetworkError, error.what(), 0, 0});
    }
}

std::expected<std::vector<ModelSummary>, LLMError>
OllamaClient::list_tags()
{
    return fetch_model_list("/api/tags");
}

std::expected<std::vector<ModelSummary>, LLMError>
OllamaClient::list_running()
{
    return fetch_model_list("/api/ps");
}

NativeToolChatResult OllamaClient::chat_with_native_tools(
    const std::vector<ChatMessage>& messages,
    const std::vector<NativeToolSpec>& tools)
{
    const auto invalid = [](std::string message) -> NativeToolChatResult {
        return std::unexpected(LLMError{LLMErrorType::InvalidRequest, std::move(message), 0, 0});
    };
    if (!m_curl) {
        return std::unexpected(LLMError{LLMErrorType::NetworkError,
            "OllamaClient handle is null (moved-from instance).", 0, 0});
    }
    if (messages.empty() || tools.empty()) {
        return invalid("Messages and tool definitions must be nonempty.");
    }
    if (const auto cfg_check = validate_llm_config(m_config); !cfg_check) {
        return std::unexpected(cfg_check.error());
    }
    if (const auto vis_check = check_multimodal_capability(messages); !vis_check) {
        return std::unexpected(vis_check.error());
    }

    try {
        std::unordered_set<std::string> known_names;
        nlohmann::json jtools = nlohmann::json::array();
        for (const auto& tool : tools) {
            if (!is_valid_tool_name(tool.name) || !known_names.insert(tool.name).second) {
                return invalid("Invalid or duplicate tool name: " + tool.name);
            }
            auto params = nlohmann::json::parse(
                tool.parameters_json.empty() ? R"({"type":"object","properties":{}})" : tool.parameters_json,
                nullptr, false);
            if (params.is_discarded() || !params.is_object() ||
                !params.contains("type") || params["type"] != "object" ||
                !is_self_contained_schema(params)) {
                return invalid("Invalid tool parameters JSON Schema for: " + tool.name);
            }
            jtools.push_back({
                {"type", "function"},
                {"function", {
                    {"name", tool.name},
                    {"description", tool.description},
                    {"parameters", std::move(params)}
                }}
            });
        }

        auto payload = build_payload(messages);
        payload["tools"] = std::move(jtools);
        if (!m_config.think.has_value()) {
            payload["think"] = false;
        }

        const std::string url = normalized_base_url() + "/api/chat";
        const auto t_start = std::chrono::steady_clock::now();
        HttpResult transport = http_post(url, payload.dump());
        const long long latency_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t_start).count();

        if (transport.curl_code != CURLE_OK || transport.status_code != 200) {
            auto mapped = parse_ollama_response(transport, latency_ms);
            return std::unexpected(mapped.error());
        }

        const std::string raw = transport.body;
        const auto doc = nlohmann::json::parse(raw, nullptr, false);
        if (doc.is_discarded() || !doc.is_object() ||
            !doc.contains("message") || !doc["message"].is_object()) {
            return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                "Expected JSON object with 'message' from /api/chat.",
                static_cast<int>(transport.status_code), latency_ms});
        }
        if (doc.contains("error") && !doc["error"].is_null()) {
            const std::string detail = doc["error"].is_string()
                ? doc["error"].get<std::string>() : doc["error"].dump().substr(0, 256);
            return std::unexpected(LLMError{LLMErrorType::HttpError,
                "API error: " + detail, static_cast<int>(transport.status_code), latency_ms});
        }
        if (doc.contains("done") && doc["done"] != true) {
            return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                "Incomplete non-streaming response (done != true).",
                static_cast<int>(transport.status_code), latency_ms});
        }

        const auto& msg = doc["message"];
        if (msg.contains("role") && msg["role"] != "assistant") {
            return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                "Expected assistant role in response message.",
                static_cast<int>(transport.status_code), latency_ms});
        }

        std::string content;
        if (msg.contains("content") && !msg["content"].is_null()) {
            if (!msg["content"].is_string()) {
                return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                    "Response message.content must be string or null.",
                    static_cast<int>(transport.status_code), latency_ms});
            }
            content = msg["content"].get<std::string>();
        }

        std::vector<ToolCallRecord> parsed_calls;
        if (msg.contains("tool_calls") && !msg["tool_calls"].is_null()) {
            if (!msg["tool_calls"].is_array()) {
                return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                    "Response message.tool_calls must be an array.",
                    static_cast<int>(transport.status_code), latency_ms});
            }
            if (msg["tool_calls"].size() > kMaxNativeCalls) {
                return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                    "Too many native tool_calls in single response.",
                    static_cast<int>(transport.status_code), latency_ms});
            }
            if (!msg["tool_calls"].empty() &&
                doc.contains("done_reason") && doc["done_reason"] == "length") {
                return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                    "Truncated native tool_calls (done_reason=length).",
                    static_cast<int>(transport.status_code), latency_ms});
            }
            for (const auto& item : msg["tool_calls"]) {
                if (!item.is_object() ||
                    (item.contains("type") && item["type"] != "function") ||
                    !item.contains("function") || !item["function"].is_object()) {
                    return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                        "Malformed native tool_call object.",
                        static_cast<int>(transport.status_code), latency_ms});
                }
                const auto& fn = item["function"];
                if (!fn.contains("name") || !fn["name"].is_string()) {
                    return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                        "Missing function.name in native tool_call.",
                        static_cast<int>(transport.status_code), latency_ms});
                }
                const std::string name = fn["name"].get<std::string>();
                if (!is_valid_tool_name(name) || !known_names.contains(name)) {
                    return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                        "Unknown or invalid tool name in native tool_call: " + name,
                        static_cast<int>(transport.status_code), latency_ms});
                }
                if (!fn.contains("arguments")) {
                    return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                        "Missing function.arguments in native tool_call: " + name,
                        static_cast<int>(transport.status_code), latency_ms});
                }
                nlohmann::json args = fn["arguments"];
                if (args.is_string()) {
                    args = nlohmann::json::parse(args.get<std::string>(), nullptr, false);
                }
                if (args.is_discarded() || !args.is_object()) {
                    return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                        "function.arguments must decode to a JSON object for: " + name,
                        static_cast<int>(transport.status_code), latency_ms});
                }
                ToolCallRecord rec;
                if (item.contains("id") && item["id"].is_string()) {
                    rec.id = item["id"].get<std::string>();
                }
                rec.name = name;
                rec.arguments = args.dump();
                parsed_calls.push_back(std::move(rec));
            }
        }

        if (!msg.contains("content") && parsed_calls.empty()) {
            return std::unexpected(LLMError{LLMErrorType::MalformedJson,
                "Missing both content and nonempty tool_calls.",
                static_cast<int>(transport.status_code), latency_ms});
        }

        // Reuse metadata validation (tokens, duration, done_reason) while allowing empty content on tool_calls.
        nlohmann::json metadata_doc = doc;
        metadata_doc["message"]["content"] = content;
        transport.body = metadata_doc.dump();
        auto metadata = parse_ollama_response(transport, latency_ms);
        if (!metadata) {
            return std::unexpected(metadata.error());
        }
        return NativeToolChatResponse{std::move(*metadata), std::move(parsed_calls), raw};
    } catch (const nlohmann::json::exception& error) {
        return std::unexpected(LLMError{LLMErrorType::MalformedJson, error.what(), 0, 0});
    } catch (const std::invalid_argument& error) {
        return invalid(error.what());
    } catch (const std::exception& error) {
        return std::unexpected(LLMError{LLMErrorType::NetworkError, error.what(), 0, 0});
    }
}

LLMResult OllamaClient::parse_ollama_response(
    const HttpResult& result,
    long long         latency_ms) const
{
    if (result.curl_code != CURLE_OK) {
        const LLMErrorType err_type = map_curl_error(result.curl_code);
        std::string err_msg =
            std::string("[libcurl] ") + curl_easy_strerror(result.curl_code);
        if (err_type == LLMErrorType::Timeout) {
            err_msg += " | Qua thoi gian cho. Kiem tra model da san sang; "
                       "co the tang timeout_ms hoac giam max_tokens.";
        } else if (result.curl_code == CURLE_SSL_CACERT_BADFILE ||
                   result.curl_code == CURLE_PEER_FAILED_VERIFICATION) {
            err_msg += " | Kiem tra bien moi truong CURL_CA_BUNDLE hoac SSL_CERT_FILE "
                       "tro toi tep CA bundle (.pem/.crt) hop le va doc duoc.";
        } else {
            err_msg += " | Kiem tra Internet, URL Ollama va phien Kaggle/ngrok con chay. "
                       "localhost tren Windows chi tro den may Windows.";
        }
        return make_error(err_type, err_msg, 0, latency_ms);
    }

    if (result.status_code != 200) {
        std::string err_detail;
        const auto err_json = nlohmann::json::parse(result.body, nullptr, false);
        if (err_json.is_object() && err_json.contains("error") && err_json["error"].is_string()) {
            err_detail = err_json["error"].get<std::string>();
        } else {
            err_detail = result.body.substr(0, 512);
        }

        std::string err_msg =
            "HTTP " + std::to_string(result.status_code) +
            " — " + err_detail;
        if (result.status_code == 401) {
            err_msg += " | Kiem tra EDUSCHEDULE_API_USERNAME va EDUSCHEDULE_API_PASSWORD.";
        } else if (result.status_code == 403) {
            err_msg += " | Endpoint hoac method bi chinh sach ngrok chan.";
        }
        return make_error(LLMErrorType::HttpError, err_msg,
                          static_cast<int>(result.status_code), latency_ms);
    }

    // Dùng allow_exceptions=false → không throw, kiểm tra is_discarded()
    const auto j = nlohmann::json::parse(result.body, nullptr, false);

    if (j.is_discarded()) {
        const std::string preview = result.body.substr(0, 256);
        std::string hint;
        if (preview.find("ERR_NGROK") != std::string::npos ||
            preview.find("<!DOCTYPE html") != std::string::npos ||
            preview.find("<html") != std::string::npos) {
            hint = " | Co the endpoint ngrok dang offline hoac tra trang HTML canh bao.";
        }
        return make_error(LLMErrorType::MalformedJson,
                          "Failed to parse Ollama JSON response. Preview: " + preview + hint,
                          static_cast<int>(result.status_code), latency_ms);
    }

    if (!j.is_object()) {
        return make_error(LLMErrorType::MalformedJson,
                          "Expected JSON object from Ollama response.",
                          static_cast<int>(result.status_code), latency_ms);
    }

    if (j.contains("error") && !j["error"].is_null()) {
        const std::string err_detail = j["error"].is_string()
            ? j["error"].get<std::string>()
            : j["error"].dump().substr(0, 256);
        return make_error(LLMErrorType::HttpError,
                          "Ollama API error: " + err_detail,
                          static_cast<int>(result.status_code), latency_ms);
    }

    // .value() cũng có thể báo lỗi nếu trường tồn tại nhưng sai kiểu.
    try {
        // Không để số âm, số thực hoặc số quá lớn trở thành thống kê token sai.
        for (const char* field : {"prompt_eval_count", "eval_count"}) {
            if (j.contains(field) && (!j[field].is_number_integer() ||
                j[field] < 0 || j[field] > std::numeric_limits<int>::max())) {
                return make_error(LLMErrorType::MalformedJson,
                                  std::string("Invalid field: ") + field,
                                  static_cast<int>(result.status_code), latency_ms);
            }
        }
        if (j.contains("total_duration") && (!j["total_duration"].is_number_integer() ||
            j["total_duration"] < 0 || j["total_duration"] > std::numeric_limits<int64_t>::max())) {
            return make_error(LLMErrorType::MalformedJson, "Invalid total_duration",
                              static_cast<int>(result.status_code), latency_ms);
        }
        LLMResponse resp;
        resp.latency_ms   = latency_ms;
        resp.http_status  = static_cast<int>(result.status_code);
        if (j.contains("model") && !j["model"].is_null()) {
            resp.model_used = j.at("model").get<std::string>();
        } else {
            resp.model_used = m_config.model_name;
        }

        // Token counts (Harness metrics)
        resp.prompt_tokens     = j.value("prompt_eval_count", 0);
        resp.completion_tokens = j.value("eval_count",        0);
        if (resp.prompt_tokens > std::numeric_limits<int>::max() - resp.completion_tokens) {
            return make_error(LLMErrorType::MalformedJson, "Token total is too large",
                              static_cast<int>(result.status_code), latency_ms);
        }
        resp.total_tokens      = resp.prompt_tokens + resp.completion_tokens;

        // Thời gian từ Ollama (nanoseconds → milliseconds)
        const int64_t total_ns        = j.value("total_duration", int64_t{0});
        resp.ollama_total_duration_ms = total_ns / 1'000'000;

        // Kiểm tra truncation (xử lý an toàn cả khi done_reason là null)
        if (j.contains("done_reason") && !j["done_reason"].is_null()) {
            if (!j["done_reason"].is_string()) {
                return make_error(LLMErrorType::MalformedJson, "Invalid done_reason",
                                  static_cast<int>(result.status_code), latency_ms);
            }
            resp.truncated = (j["done_reason"].get<std::string>() == "length");
        } else {
            resp.truncated = false;
        }

        resp.content = j.at("message").at("content").get<std::string>();
        return resp;
    } catch (const nlohmann::json::exception& e) {
        // JSON hợp lệ nhưng schema không đúng — trường hợp Ollama version cũ
        return make_error(
            LLMErrorType::MalformedJson,
            std::string("Unexpected Ollama schema — ") + e.what() +
            " | Body: " + result.body.substr(0, 256),
            static_cast<int>(result.status_code), latency_ms);
    }

}

LLMErrorType OllamaClient::map_curl_error(CURLcode code) noexcept
{
    switch (code) {
        case CURLE_OPERATION_TIMEDOUT:   return LLMErrorType::Timeout;
        case CURLE_COULDNT_CONNECT:      return LLMErrorType::ConnectionRefused;
        default:                         return LLMErrorType::NetworkError;
    }
}

std::expected<std::unique_ptr<LLMClient>, LLMError>
create_llm_client(const LLMConfig& config)
{
    if (const auto cfg_check = validate_llm_config(config); !cfg_check) {
        return std::unexpected(cfg_check.error());
    }
    try {
        return std::make_unique<OllamaClient>(config);
    } catch (const std::exception& error) {
        return std::unexpected(LLMError{LLMErrorType::NetworkError, error.what(), 0, 0});
    }
}

std::unique_ptr<LLMClient>
create_llm_client(std::string_view backend, const LLMConfig& config)
{
    if (!is_supported_ollama_backend(backend)) {
        return nullptr;
    }
    LLMConfig resolved = config;
    resolved.backend = std::string(backend);
    auto created = create_llm_client(resolved);
    if (!created) {
        return nullptr;
    }
    return std::move(*created);
}

} // namespace edu_schedule
