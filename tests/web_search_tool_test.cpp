#include "tools/web_search_tool.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace edu_schedule;

namespace {

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << "\n";
        std::exit(1);
    }
}

void writeTextFile(const std::filesystem::path& path, std::string_view content) {
    std::ofstream out(path, std::ios::binary);
    out << content;
}

void setEnvVar(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    if (value.empty()) unsetenv(name);
    else setenv(name, value.c_str(), 1);
#endif
}

struct EnvGuard {
    std::string name;
    std::string previous;
    explicit EnvGuard(const char* envName) : name(envName) {
        if (const char* cur = std::getenv(envName)) previous = cur;
    }
    ~EnvGuard() { setEnvVar(name.c_str(), previous); }
};

#ifdef _WIN32
using SocketHandle = SOCKET;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
void closeSock(SocketHandle s) { if (s != INVALID_SOCKET) closesocket(s); }
#else
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;
void closeSock(SocketHandle s) { if (s >= 0) close(s); }
#endif

// Mock HTTP loopback server cục bộ cho unit test offline (không phụ thuộc Internet).
class OneShotHttpServer {
public:
    OneShotHttpServer(int statusCode, std::string body, int delayMs = 0)
        : statusCode_(statusCode), body_(std::move(body)), delayMs_(delayMs) {
        listenSock_ = socket(AF_INET, SOCK_STREAM, 0);
        check(listenSock_ != kInvalidSocket, "Cannot create loopback test socket");

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        check(bind(listenSock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0,
              "Cannot bind loopback test socket");

        socklen_t len = sizeof(addr);
        check(getsockname(listenSock_, reinterpret_cast<sockaddr*>(&addr), &len) == 0,
              "Cannot inspect bound loopback port");
        port_ = ntohs(addr.sin_port);
        check(listen(listenSock_, 2) == 0, "Cannot listen on loopback test socket");

        worker_ = std::thread([this]() { serveOne(); });
    }

    ~OneShotHttpServer() {
        stop_.store(true);
        closeSock(listenSock_);
        if (worker_.joinable()) worker_.join();
    }

    std::string url() const {
        return "http://127.0.0.1:" + std::to_string(port_) + "/";
    }

private:
    void serveOne() {
        SocketHandle client = accept(listenSock_, nullptr, nullptr);
        if (client == kInvalidSocket) return;
        char buf[2048];
        (void)recv(client, buf, sizeof(buf), 0);

        if (delayMs_ > 0) {
            for (int elapsed = 0; elapsed < delayMs_ && !stop_.load(); elapsed += 50) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            closeSock(client);
            return;
        }

        const char* statusText = (statusCode_ == 200) ? "OK" : "Internal Server Error";
        const std::string response =
            "HTTP/1.1 " + std::to_string(statusCode_) + " " + statusText + "\r\n"
            "Content-Type: application/json\r\n"
            "Content-Length: " + std::to_string(body_.size()) + "\r\n"
            "Connection: close\r\n\r\n" + body_;
        (void)send(client, response.data(), static_cast<int>(response.size()), 0);
        closeSock(client);
    }

    SocketHandle listenSock_ = kInvalidSocket;
    int port_ = 0;
    int statusCode_ = 200;
    std::string body_;
    int delayMs_ = 0;
    std::atomic<bool> stop_{false};
    std::thread worker_;
};

} // namespace

int main() {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    WSADATA wsaData{};
    check(WSAStartup(MAKEWORD(2, 2), &wsaData) == 0, "WSAStartup failed");
#endif
    std::cout << "=== [TASK-20 / R17] Unit Test: WebSearchTool ===\n";

    std::error_code ec;
    const auto tmpDir = std::filesystem::temp_directory_path();
    const auto searxMockPath = tmpDir / "eduschedule_task20_searx_mock.json";
    const auto ddgMockPath = tmpDir / "eduschedule_task20_ddg_mock.json";
    const auto fakeCaPath = tmpDir / "eduschedule_task20_fake_ca.pem";
    std::filesystem::remove(searxMockPath, ec);
    std::filesystem::remove(ddgMockPath, ec);
    std::filesystem::remove(fakeCaPath, ec);

    writeTextFile(searxMockPath, R"JSON({
        "results": [
            {
                "title": "C++20 std::format Reference - cppreference",
                "url": "https://en.cppreference.com/w/cpp/utility/format/format",
                "snippet": "Format args according to the format string fmt."
            },
            {
                "title": "SQLite C/C++ Prepared Statements Guide",
                "url": "https://www.sqlite.org/c3ref/stmt.html",
                "snippet": "Using sqlite3_prepare_v2 and parameter binding to prevent SQL Injection."
            }
        ]
    })JSON");

    writeTextFile(ddgMockPath, R"JSON({
        "Heading": "Directed Acyclic Graph",
        "AbstractText": "Topological sorting using Kahn algorithm for task dependencies.",
        "AbstractURL": "https://duckduckgo.com/Directed_acyclic_graph",
        "AbstractSource": "Wikipedia",
        "RelatedTopics": [
            {
                "Text": "Kahn algorithm - Computes linear ordering of vertices in a DAG.",
                "FirstURL": "https://duckduckgo.com/Kahn_algorithm"
            }
        ]
    })JSON");

    writeTextFile(fakeCaPath, "-----BEGIN CERTIFICATE-----\nINVALID\n-----END CERTIFICATE-----\n");

    // 1. Hợp đồng ITool, schema() và kiểm tra đầu vào không hợp lệ
    {
        WebSearchTool tool(searxMockPath, "");
        check(tool.name() == "web_search", "Tên công cụ phải là 'web_search'");
        check(!tool.description().empty(), "Mô tả công cụ không được rỗng");

        const auto schemaJson = nlohmann::json::parse(tool.schema(), nullptr, false);
        check(!schemaJson.is_discarded() && schemaJson.is_object(), "schema() phải là JSON object hợp lệ");
        check(schemaJson.contains("required") && schemaJson["required"] == nlohmann::json::array({"query"}),
              "schema() phải khai báo required=['query']");
        check(schemaJson["properties"].contains("query") && schemaJson["properties"].contains("limit"),
              "schema() phải khai báo query và limit");

        check(!tool.execute("   ").success, "Phải từ chối truy vấn rỗng");
        check(!tool.execute("{bad_json").success, "Phải từ chối JSON sai cú pháp");
        check(!tool.execute(R"({"query": "  "})").success, "Phải từ chối trường query rỗng trong JSON");
        check(!tool.execute(R"({"query": 123})").success, "Phải từ chối query không phải string");
        check(!tool.execute(R"({"query": "SQLite", "limit": "three"})").success, "Phải từ chối limit không phải integer");
        check(!tool.execute(R"({"query": "SQLite", "limit": 0})").success, "Phải từ chối limit <= 0");
    }
    std::cout << "  [PASS] 1. Hợp đồng ITool, schema() và kiểm tra đầu vào không hợp lệ\n";

    // 2. Fallback từ lỗi kết nối sang Mock JSON + từ chối truy vấn không liên quan
    {
        WebSearchTool tool(searxMockPath, "http://127.0.0.1:1");

        const ToolResult resPlain = tool.execute("SQLite");
        check(resPlain.success, "Truy vấn từ khóa thuần phải thành công nhờ Mock Fallback");
        check(resPlain.message.find("source=mock_fallback") != std::string::npos &&
              resPlain.message.find("fallback_reason=network_error") != std::string::npos &&
              resPlain.message.find("sqlite3_prepare_v2") != std::string::npos,
              "Kết quả phải ghi rõ source=mock_fallback + fallback_reason=network_error");

        const ToolResult resJson = tool.execute(R"({"query": "cppreference", "limit": 1})");
        check(resJson.success && resJson.message.find("std::format") != std::string::npos,
              "Truy vấn JSON kèm limit=1 phải lọc đúng tài liệu C++20");

        const ToolResult resUnrelated = tool.execute("QuantumBananaUnrelatedXYZ");
        check(!resUnrelated.success && resUnrelated.message.find("status=network_error") != std::string::npos,
              "Truy vấn không khớp mock không được trả dữ liệu mock không liên quan");
    }
    std::cout << "  [PASS] 2. Mock Fallback có fallback_reason và không trả mock không liên quan\n";

    // 3. Phân tích cấu trúc DuckDuckGo JSON & thiếu tệp Mock
    {
        WebSearchTool ddgTool(ddgMockPath, "");
        const ToolResult resDdg = ddgTool.execute("Kahn");
        check(resDdg.success &&
              resDdg.message.find("Directed Acyclic Graph (Wikipedia)") != std::string::npos &&
              resDdg.message.find("Kahn algorithm") != std::string::npos,
              "Phải bóc tách đúng Heading/AbstractSource/AbstractText/RelatedTopics");

        WebSearchTool missingTool(tmpDir / "non_existent_mock_999.json", "");
        check(!missingTool.execute("test").success, "Phải trả về success=false khi mất mạng và thiếu Mock");
    }
    std::cout << "  [PASS] 3. Phân tích DuckDuckGo JSON (AbstractSource) & thiếu tệp Mock\n";

    // 4. HTTP 200 thành công với RelatedTopics lồng nhau + loại URL trùng + giới hạn limit
    {
        const std::string ddgNestedBody = R"JSON({
            "Heading": "SOLID",
            "AbstractSource": "Wikipedia",
            "AbstractText": "SOLID is a mnemonic acronym for five design principles in OOP.",
            "AbstractURL": "https://en.wikipedia.org/wiki/SOLID",
            "RelatedTopics": [
                {
                    "Text": "Duplicate SOLID - Same URL should be deduplicated.",
                    "FirstURL": "https://en.wikipedia.org/wiki/SOLID"
                },
                {
                    "Name": "Principles",
                    "Topics": [
                        {
                            "Text": "Single-responsibility principle - A class should have one reason to change.",
                            "FirstURL": "https://en.wikipedia.org/wiki/Single-responsibility_principle"
                        },
                        {
                            "Text": "Liskov substitution principle - Subtypes must be substitutable for base types.",
                            "FirstURL": "https://en.wikipedia.org/wiki/Liskov_substitution_principle"
                        }
                    ]
                }
            ]
        })JSON";
        OneShotHttpServer srv(200, ddgNestedBody);
        WebSearchTool onlineTool(searxMockPath, srv.url());
        const ToolResult res = onlineTool.execute(R"({"query": "SOLID", "limit": 3})");
        check(res.success, "HTTP 200 hợp lệ phải thành công: " + res.message);
        check(res.message.find("[web_search source=online count=3]") != std::string::npos,
              "Phải gắn nhãn source=online count=3 (đã khử URL trùng): " + res.message);
        check(res.message.find("Single-responsibility principle") != std::string::npos &&
              res.message.find("Liskov substitution principle") != std::string::npos,
              "Phải duyệt được RelatedTopics[].Topics[] lồng nhau");
        check(res.message.find("Duplicate SOLID") == std::string::npos,
              "Phải loại bỏ kết quả trùng URL");
    }
    std::cout << "  [PASS] 4. HTTP 200 online: RelatedTopics[].Topics[] lồng nhau + khử URL trùng\n";

    // 5. HTTP 200 nhưng DuckDuckGo trả rỗng -> empty_api_result
    {
        OneShotHttpServer srv(200, R"({"Heading":"","AbstractText":"","AbstractURL":"","RelatedTopics":[]})");
        WebSearchTool tool(searxMockPath, srv.url());
        const ToolResult resFallback = tool.execute("SQLite");
        check(resFallback.success &&
              resFallback.message.find("source=mock_fallback fallback_reason=empty_api_result") != std::string::npos,
              "API rỗng nhưng có mock khớp phải ghi rõ fallback_reason=empty_api_result: " + resFallback.message);
    }
    {
        OneShotHttpServer srv(200, R"({"Heading":"","AbstractText":"","AbstractURL":"","RelatedTopics":[]})");
        WebSearchTool tool(searxMockPath, srv.url());
        const ToolResult resEmpty = tool.execute("NonExistentTopicXYZ");
        check(!resEmpty.success && resEmpty.message.find("status=empty_api_result") != std::string::npos,
              "API rỗng và không có mock khớp phải báo status=empty_api_result: " + resEmpty.message);
    }
    std::cout << "  [PASS] 5. Phân biệt chính xác empty_api_result khi HTTP 200 rỗng\n";

    // 6. HTTP lỗi (500) -> http_error & JSON hỏng -> invalid_json
    {
        OneShotHttpServer srv(500, R"({"error":"server down"})");
        WebSearchTool tool(searxMockPath, srv.url());
        const ToolResult res = tool.execute("SQLite");
        check(res.success &&
              res.message.find("source=mock_fallback fallback_reason=http_error") != std::string::npos,
              "HTTP 500 phải ghi nhận fallback_reason=http_error: " + res.message);
    }
    {
        OneShotHttpServer srv(200, "{not valid json");
        WebSearchTool tool(searxMockPath, srv.url());
        const ToolResult res = tool.execute("SQLite");
        check(res.success &&
              res.message.find("source=mock_fallback fallback_reason=invalid_json") != std::string::npos,
              "Body JSON hỏng phải ghi nhận fallback_reason=invalid_json: " + res.message);
    }
    std::cout << "  [PASS] 6. Phân biệt chính xác http_error và invalid_json\n";

    // 7. CA Bundle không tồn tại -> ssl_error; CA Bundle tồn tại nhưng chứng chỉ không hợp lệ -> không crash, báo ssl_error
    {
        EnvGuard guardCurlCa("CURL_CA_BUNDLE");
        EnvGuard guardSslCa("SSL_CERT_FILE");
        setEnvVar("SSL_CERT_FILE", "");
        setEnvVar("CURL_CA_BUNDLE", (tmpDir / "definitely_missing_ca_bundle_999.pem").string());

        WebSearchTool httpsTool(searxMockPath, "https://127.0.0.1:1/");
        const ToolResult res = httpsTool.execute("SQLite");
        check(res.success &&
              res.message.find("source=mock_fallback fallback_reason=ssl_error") != std::string::npos,
              "CA Bundle không tồn tại phải báo fallback_reason=ssl_error: " + res.message);

        // Kiểm tra CA Bundle hợp lệ về mặt file (tồn tại, đọc được) được chấp nhận để truyền sang libcurl
        setEnvVar("CURL_CA_BUNDLE", fakeCaPath.string());
        const ToolResult resReadable = httpsTool.execute("SQLite");
        check(resReadable.success && resReadable.message.find("source=mock_fallback") != std::string::npos,
              "CA Bundle đọc được phải đi tiếp sang libcurl và xử lý lỗi an toàn");
    }
    std::cout << "  [PASS] 7. Xác minh kiểm tra CA Bundle (thiếu -> ssl_error, đọc được -> không crash)\n";

    // 8. Tìm kiếm từ khóa tiếng Việt có dấu (giữ nguyên byte UTF-8 & case-folding NFC)
    {
        const auto vnMockPath = tmpDir / "eduschedule_task20_vn_mock.json";
        writeTextFile(vnMockPath, R"JSON({
            "results": [
                {
                    "title": "Hướng dẫn đồ án lập trình hướng đối tượng C++23",
                    "url": "https://example.edu.vn/oop-cpp23",
                    "snippet": "Tổng hợp mẫu thiết kế Strategy, Repository và quy tắc quản lý thời gian học tập."
                }
            ]
        })JSON");
        WebSearchTool vnTool(vnMockPath, "");
        const ToolResult vnRes = vnTool.execute(R"({"query": "Đồ Án Lập Trình Hướng Đối Tượng", "limit": 2})");
        check(vnRes.success && vnRes.message.find("example.edu.vn/oop-cpp23") != std::string::npos,
              "WebSearchTool phải tìm đúng từ khóa tiếng Việt có dấu (không phân biệt hoa/thường): " + vnRes.message);
        std::filesystem::remove(vnMockPath, ec);
    }
    std::cout << "  [PASS] 8. Tìm kiếm từ khóa tiếng Việt có dấu UTF-8 chính xác\n";

    // 9. Timeout kết nối HTTP (> 6s) -> timeout
    {
        OneShotHttpServer slowSrv(200, "{}", 7500);
        WebSearchTool tool(searxMockPath, slowSrv.url());
        const ToolResult res = tool.execute("SQLite");
        check(res.success &&
              res.message.find("source=mock_fallback fallback_reason=timeout") != std::string::npos,
              "Hết thời gian chờ phải ghi nhận fallback_reason=timeout: " + res.message);
    }
    std::cout << "  [PASS] 9. Xử lý timeout HTTP -> fallback_reason=timeout\n";

    std::filesystem::remove(searxMockPath, ec);
    std::filesystem::remove(ddgMockPath, ec);
    std::filesystem::remove(fakeCaPath, ec);
#ifdef _WIN32
    WSACleanup();
#endif
    std::cout << "=== ALL WEB SEARCH TOOL TESTS PASSED! ===\n";
    return 0;
}
