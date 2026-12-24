#pragma once
#include <cstdint>
#include <expected>
#include <utility>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace edu_schedule {

enum class LLMErrorType : uint8_t {
    InvalidRequest,     ///< Đầu vào hoặc cấu hình không hợp lệ
    NetworkError,       ///< DNS, TLS hoặc lỗi truyền dữ liệu
    ConnectionRefused,  ///< Server/cổng không chấp nhận kết nối
    Timeout,            ///< Vượt quá timeout_ms trước khi nhận response
    MalformedJson,      ///< Server trả về JSON không hợp lệ hoặc sai schema
    HttpError,          ///< HTTP status code != 200 (4xx/5xx)
    InvalidImage,       ///< File ảnh không tồn tại, rỗng, hoặc sai định dạng
};

[[nodiscard]] constexpr std::string_view to_string(LLMErrorType err) noexcept
{
    switch (err) {
        case LLMErrorType::InvalidRequest:    return "InvalidRequest";
        case LLMErrorType::NetworkError:      return "NetworkError";
        case LLMErrorType::ConnectionRefused: return "ConnectionRefused";
        case LLMErrorType::Timeout:           return "Timeout";
        case LLMErrorType::MalformedJson:     return "MalformedJson";
        case LLMErrorType::HttpError:         return "HttpError";
        case LLMErrorType::InvalidImage:      return "InvalidImage";
    }
    return "Unknown";
}

// Cấu hình dùng chung cho client và Agent.
struct LLMConfig {
    std::string backend             = "local_ollama";          ///< "local_ollama" | "kaggle_remote" | "ollama"
    std::string base_url            = "http://localhost:11434"; ///< Host:Port hoặc URL ngrok HTTPS
    std::string model_name          = "qwen4-35b-a3b";         ///< Tên model mặc định (vd: "qwen4-35b-a3b", "qwen3.8:27b")
    std::string api_username;                                  ///< HTTP Basic Auth username (từ env, không hard-code)
    std::string api_password;                                  ///< HTTP Basic Auth password (từ env, không log/lưu)
    std::string ca_bundle_path;                                ///< Đường dẫn CA bundle (.pem/.crt); rỗng -> đọc CURL_CA_BUNDLE / SSL_CERT_FILE
    float       temperature         = 0.7f;   ///< Độ sáng tạo [0.0 - 2.0]
    int         max_tokens          = 2048;   ///< Số dương: giới hạn token (Strata bridge mặc định 2048, tối đa 4096)
    long        timeout_ms          = 300000; ///< Timeout tổng (ms); hữu hạn, kaggle_remote mặc định 600000
    long        connect_timeout_ms  = 10000;  ///< Timeout kết nối riêng (ms)
    bool        verify_ssl          = true;   ///< Xác minh chứng chỉ HTTPS (bắt buộc true với kaggle_remote)
    bool        follow_redirect     = true;   ///< Theo HTTP redirect (không gửi Basic Auth sang origin khác)
    std::optional<bool> think;               ///< nullopt giữ mặc định model; R05/Agent có thể đặt false.
    std::optional<std::string> response_format; ///< nullopt bình thường; "json" hoặc JSON Schema string tự chứa (không $ref)
};

// Nạp cấu hình kết nối từ biến môi trường EDUSCHEDULE_* (Cell 14 Notebook Kaggle).
// Không ghi đè giá trị đã truyền tường minh qua CLI; không ghi hay in mật khẩu.
void apply_env_config(LLMConfig& config,
                      bool has_explicit_url = false,
                      bool has_explicit_timeout = false);

// Đọc model mặc định theo thứ tự ưu tiên: CLI > EDUSCHEDULE_MODEL > MODEL (Cell 14).
void apply_env_model(std::string& model_name);

// Một lời gọi tool gắn trên tin nhắn assistant trong lịch sử native tool calling.
struct ToolCallRecord {
    std::string id;        ///< Định danh tool call (bảo toàn để ghép với role="tool")
    std::string name;      ///< Tên function/tool
    std::string arguments; ///< Chuỗi JSON object của arguments
};

// Đặc tả tool độc lập thư viện JSON để giao diện LLMClient không phụ thuộc concrete parser.
struct NativeToolSpec {
    std::string name;
    std::string description;
    std::string parameters_json; ///< JSON Schema object string (type="object", không $ref)
};

// Metadata và năng lực thực tế của model/provider từ /api/show (tương thích Ollama & Strata).
struct ModelCapabilities {
    std::string model;
    std::string provider;       ///< vd: "strata" (rỗng nếu server không cung cấp)
    std::string upstream_model; ///< vd: "qwen4-35b-a3b-compact"
    int context_length = 0;     ///< vd: 32768 (0 nếu không rõ)
    std::vector<std::string> capabilities; ///< vd: ["completion", "tools"]
    bool probed = false;

    [[nodiscard]] bool supports(std::string_view cap) const noexcept
    {
        for (const auto& item : capabilities) {
            if (item == cap) return true;
        }
        return false;
    }

    [[nodiscard]] bool supports_tools() const noexcept { return supports("tools"); }
    [[nodiscard]] bool supports_vision() const noexcept { return supports("vision"); }
};

// Một mục model trả về từ GET /api/tags hoặc GET /api/ps.
struct ModelSummary {
    std::string name;
    std::string model;
    int context_length = 0;
};

// Một tin nhắn gửi AI. Danh sách ảnh rỗng nghĩa là chỉ gửi văn bản.
struct ChatMessage {
    std::string                 role;           ///< "system" | "user" | "assistant" | "tool"
    std::string                 content;        ///< Nội dung văn bản
    std::vector<std::string>    base64_images;  ///< Danh sách ảnh Base64 (để trống nếu text-only)
    std::vector<ToolCallRecord> tool_calls{};   ///< Danh sách native tool calls (chỉ role="assistant")
    std::string                 tool_call_id{}; ///< Định danh call tương ứng (chỉ role="tool")
    std::string                 tool_name{};    ///< Tên tool tương ứng (chỉ role="tool")

    /// Tạo tin nhắn "system" (định hướng hành vi model)
    [[nodiscard]] static ChatMessage system(std::string content_str)
    {
        return { "system", std::move(content_str), {} };
    }

    /// Tạo tin nhắn "user" text-only
    [[nodiscard]] static ChatMessage user(std::string content_str)
    {
        return { "user", std::move(content_str), {} };
    }

    /// Tạo tin nhắn "user" kèm danh sách ảnh Base64 (multimodal)
    [[nodiscard]] static ChatMessage user_with_images(
        std::string              content_str,
        std::vector<std::string> images)
    {
        return { "user", std::move(content_str), std::move(images) };
    }

    /// Tạo tin nhắn "assistant" (dùng trong few-shot prompting hoặc phản hồi thường)
    [[nodiscard]] static ChatMessage assistant(std::string content_str)
    {
        return { "assistant", std::move(content_str), {} };
    }

    /// Tạo tin nhắn "assistant" có native tool_calls (content có thể rỗng)
    [[nodiscard]] static ChatMessage assistant_tool_calls(
        std::string                 content_str,
        std::vector<ToolCallRecord> calls)
    {
        ChatMessage m{ "assistant", std::move(content_str), {} };
        m.tool_calls = std::move(calls);
        return m;
    }

    /// Tạo tin nhắn "tool" trả kết quả cho một tool_call_id đang chờ
    [[nodiscard]] static ChatMessage tool(
        std::string call_id,
        std::string name,
        std::string result_content)
    {
        ChatMessage m{ "tool", std::move(result_content), {} };
        m.tool_call_id = std::move(call_id);
        m.tool_name = std::move(name);
        return m;
    }

    /// Kiểm tra xem tin nhắn này có kèm ảnh không
    [[nodiscard]] bool is_multimodal() const noexcept
    {
        return !base64_images.empty();
    }
};

// Chỉ chứa dữ liệu khi gọi thành công. Lỗi được giữ riêng trong LLMError.
struct LLMResponse {
    std::string content;

    int prompt_tokens     = 0; ///< prompt_eval_count từ Ollama
    int completion_tokens = 0; ///< eval_count từ Ollama
    int total_tokens      = 0; ///< prompt_tokens + completion_tokens

    long long latency_ms           = 0; ///< Đo bằng std::chrono từ gửi đến nhận xong
    long long ollama_total_duration_ms = 0; ///< total_duration từ Ollama (ns → ms)

    int                         http_status = 0; ///< HTTP status code (0 nếu không kết nối được)

    std::string model_used;    ///< Tên model thực tế đã dùng
    bool        truncated = false; ///< true nếu done_reason = "length"
};

struct LLMError {
    LLMErrorType type;
    std::string message;
    int http_status = 0;    // 0 nếu chưa nhận được HTTP response.
    long long latency_ms = 0;
};

// Có kết quả thì đọc result->content; có lỗi thì đọc result.error().message.
using LLMResult = std::expected<LLMResponse, LLMError>;

// Kết quả của một lượt gọi native tool calling qua giao diện trừu tượng LLMClient.
struct NativeToolChatResponse {
    LLMResponse                 response;
    std::vector<ToolCallRecord> tool_calls;
    std::string                 raw_response;
};
using NativeToolChatResult = std::expected<NativeToolChatResponse, LLMError>;

// Giao diện: lớp con phải tự cài đặt chat(), set_config(), get_config().
class LLMClient {
public:

    LLMClient()                            = default;
    virtual ~LLMClient()                   = default;

    // Non-copyable (handle tài nguyên bên trong không thể copy an toàn)
    LLMClient(const LLMClient&)            = delete;
    LLMClient& operator=(const LLMClient&) = delete;

    // Movable
    LLMClient(LLMClient&&)                 = default;
    LLMClient& operator=(LLMClient&&)      = default;

    [[nodiscard]] virtual LLMResult
    chat(const std::vector<ChatMessage>& messages) = 0;

    [[nodiscard]] virtual LLMResult
    chat(std::string_view prompt)
    {
        return chat({ ChatMessage::user(std::string(prompt)) });
    }

    // Gọi chat kèm danh sách native tools (mặc định báo không hỗ trợ để giữ tương thích mock cũ).
    [[nodiscard]] virtual NativeToolChatResult
    chat_with_native_tools(const std::vector<ChatMessage>& messages,
                           const std::vector<NativeToolSpec>& tools)
    {
        (void)messages;
        (void)tools;
        return std::unexpected(LLMError{
            LLMErrorType::InvalidRequest,
            "LLMClient implementation does not support native tool calling.",
            0, 0});
    }

    // Truy vấn năng lực model/backend (vd /api/show); mặc định trả probed=false.
    [[nodiscard]] virtual std::expected<ModelCapabilities, LLMError>
    query_capabilities()
    {
        return ModelCapabilities{};
    }

    virtual void set_config(const LLMConfig& config)     = 0;
    [[nodiscard]] virtual const LLMConfig& get_config() const noexcept = 0;

    virtual void switch_model(std::string_view model_name)
    {
        LLMConfig cfg = get_config();
        cfg.model_name = std::string(model_name);
        set_config(cfg);
    }

    [[nodiscard]] static std::optional<std::string>
    load_image_as_base64(const std::filesystem::path& path);

    [[nodiscard]] static std::pair<std::vector<std::string>, std::vector<std::filesystem::path>>
    load_images_as_base64(const std::vector<std::filesystem::path>& paths);

protected:
    [[nodiscard]] static LLMResult make_error(
        LLMErrorType        type,
        std::string         message,
        int                 http_status = 0,
        long long           latency_ms  = 0)
    {
        return std::unexpected(LLMError{type, std::move(message), http_status, latency_ms});
    }
};

// Kiểm tra tính hợp lệ của LLMConfig (backend, endpoint, model, temperature, timeout, auth, TLS).
// Không ghi/trả mật khẩu trong thông báo lỗi; không tự động fallback sang mock.
[[nodiscard]] std::expected<void, LLMError>
validate_llm_config(const LLMConfig& config);

// Factory trả kết quả có lỗi tường minh theo config.backend ("local_ollama", "kaggle_remote", "ollama").
[[nodiscard]] std::expected<std::unique_ptr<LLMClient>, LLMError>
create_llm_client(const LLMConfig& config);

// Factory tương thích ngược theo tên backend; trả nullptr nếu backend hoặc config không hợp lệ.
[[nodiscard]] std::unique_ptr<LLMClient>
create_llm_client(std::string_view backend, const LLMConfig& config);

} // namespace edu_schedule
