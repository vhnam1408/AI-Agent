#include "web_search_tool.h"

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace edu_schedule {

namespace {

struct SearchItem {
    std::string title;
    std::string url;
    std::string snippet;
};

enum class FetchStatus {
    Ok,
    EmptyEndpoint,
    SslError,
    Timeout,
    NetworkError,
    HttpError
};

struct FetchResult {
    FetchStatus status = FetchStatus::NetworkError;
    std::string body;
    long httpStatus = 0;
};

struct CurlEasyDeleter {
    void operator()(CURL* handle) const noexcept {
        if (handle != nullptr) curl_easy_cleanup(handle);
    }
};

struct CurlStringDeleter {
    void operator()(char* str) const noexcept {
        if (str != nullptr) curl_free(str);
    }
};

std::string trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\n\r");
    if (first == std::string_view::npos) return {};
    const auto last = s.find_last_not_of(" \t\n\r");
    return std::string(s.substr(first, last - first + 1));
}

// Case-folding UTF-8 cho ASCII và chữ hoa tiếng Việt chuẩn NFC.
std::string toLower(std::string_view s) {
    static const std::unordered_map<std::string_view, std::string_view> kVnUpperToLower = {
        {"\xC3\x80", "\xC3\xA0"}, {"\xC3\x81", "\xC3\xA1"}, {"\xC3\x82", "\xC3\xA2"}, {"\xC3\x83", "\xC3\xA3"},
        {"\xC3\x88", "\xC3\xA8"}, {"\xC3\x89", "\xC3\xA9"}, {"\xC3\x8A", "\xC3\xAA"},
        {"\xC3\x8C", "\xC3\xAC"}, {"\xC3\x8D", "\xC3\xAD"},
        {"\xC3\x92", "\xC3\xB2"}, {"\xC3\x93", "\xC3\xB3"}, {"\xC3\x94", "\xC3\xB4"}, {"\xC3\x95", "\xC3\xB5"},
        {"\xC3\x99", "\xC3\xB9"}, {"\xC3\x9A", "\xC3\xBA"}, {"\xC3\x9D", "\xC3\xBD"},
        {"\xC4\x82", "\xC4\x83"}, {"\xC4\x90", "\xC4\x91"}, {"\xC4\xA8", "\xC4\xA9"},
        {"\xC5\xA8", "\xC5\xA9"}, {"\xC6\xA0", "\xC6\xA1"}, {"\xC6\xAF", "\xC6\xB0"},
        {"\xE1\xBA\xA0", "\xE1\xBA\xA1"}, {"\xE1\xBA\xA2", "\xE1\xBA\xA3"}, {"\xE1\xBA\xA4", "\xE1\xBA\xA5"},
        {"\xE1\xBA\xA6", "\xE1\xBA\xA7"}, {"\xE1\xBA\xA8", "\xE1\xBA\xA9"}, {"\xE1\xBA\xAA", "\xE1\xBA\xAB"},
        {"\xE1\xBA\xAC", "\xE1\xBA\xAD"}, {"\xE1\xBA\xAE", "\xE1\xBA\xAF"}, {"\xE1\xBA\xB0", "\xE1\xBA\xB1"},
        {"\xE1\xBA\xB2", "\xE1\xBA\xB3"}, {"\xE1\xBA\xB4", "\xE1\xBA\xB5"}, {"\xE1\xBA\xB6", "\xE1\xBA\xB7"},
        {"\xE1\xBA\xB8", "\xE1\xBA\xB9"}, {"\xE1\xBA\xBA", "\xE1\xBA\xBB"}, {"\xE1\xBA\xBC", "\xE1\xBA\xBD"},
        {"\xE1\xBA\xBE", "\xE1\xBA\xBF"}, {"\xE1\xBB\x80", "\xE1\xBB\x81"}, {"\xE1\xBB\x82", "\xE1\xBB\x83"},
        {"\xE1\xBB\x84", "\xE1\xBB\x85"}, {"\xE1\xBB\x86", "\xE1\xBB\x87"}, {"\xE1\xBB\x88", "\xE1\xBB\x89"},
        {"\xE1\xBB\x8A", "\xE1\xBB\x8B"}, {"\xE1\xBB\x8C", "\xE1\xBB\x8D"}, {"\xE1\xBB\x8E", "\xE1\xBB\x8F"},
        {"\xE1\xBB\x90", "\xE1\xBB\x91"}, {"\xE1\xBB\x92", "\xE1\xBB\x93"}, {"\xE1\xBB\x94", "\xE1\xBB\x95"},
        {"\xE1\xBB\x96", "\xE1\xBB\x97"}, {"\xE1\xBB\x98", "\xE1\xBB\x99"}, {"\xE1\xBB\x9A", "\xE1\xBB\x9B"},
        {"\xE1\xBB\x9C", "\xE1\xBB\x9D"}, {"\xE1\xBB\x9E", "\xE1\xBB\x9F"}, {"\xE1\xBB\xA0", "\xE1\xBB\xA1"},
        {"\xE1\xBB\xA2", "\xE1\xBB\xA3"}, {"\xE1\xBB\xA4", "\xE1\xBB\xA5"}, {"\xE1\xBB\xA6", "\xE1\xBB\xA7"},
        {"\xE1\xBB\xA8", "\xE1\xBB\xA9"}, {"\xE1\xBB\xAA", "\xE1\xBB\xAB"}, {"\xE1\xBB\xAC", "\xE1\xBB\xAD"},
        {"\xE1\xBB\xAE", "\xE1\xBB\xAF"}, {"\xE1\xBB\xB0", "\xE1\xBB\xB1"}, {"\xE1\xBB\xB2", "\xE1\xBB\xB3"},
        {"\xE1\xBB\xB4", "\xE1\xBB\xB5"}, {"\xE1\xBB\xB6", "\xE1\xBB\xB7"}, {"\xE1\xBB\xB8", "\xE1\xBB\xB9"}
    };

    std::string out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size()) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        if (b < 0x80U) {
            out.push_back(static_cast<char>(std::tolower(b)));
            ++i;
            continue;
        }
        std::size_t seqLen = 1;
        if ((b & 0xE0U) == 0xC0U) seqLen = 2;
        else if ((b & 0xF0U) == 0xE0U) seqLen = 3;
        else if ((b & 0xF8U) == 0xF0U) seqLen = 4;

        if (i + seqLen <= s.size()) {
            const std::string_view slice = s.substr(i, seqLen);
            if (const auto it = kVnUpperToLower.find(slice); it != kVnUpperToLower.end()) {
                out.append(it->second);
            } else {
                out.append(slice);
            }
            i += seqLen;
        } else {
            out.push_back(s[i++]);
        }
    }
    return out;
}

std::string readEnvTrimmed(const char* name) {
    const char* raw = std::getenv(name);
    if (raw == nullptr) return {};
    return trim(raw);
}

bool isReadableRegularFile(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || ec) return false;
    if (!std::filesystem::is_regular_file(path, ec) || ec) return false;
    std::ifstream probe(path, std::ios::binary);
    return probe.is_open() && probe.good();
}

// Đọc CA bundle theo thứ tự CURL_CA_BUNDLE -> SSL_CERT_FILE giống OllamaClient.
// Trả true nếu hợp lệ hoặc không cấu hình tường minh (dùng CA mặc định của libcurl);
// trả false nếu người dùng chỉ định biến môi trường nhưng tệp không tồn tại / không đọc được.
bool resolveCaBundle(std::string& outPath) {
    outPath.clear();
    std::string candidate = readEnvTrimmed("CURL_CA_BUNDLE");
    if (candidate.empty()) {
        candidate = readEnvTrimmed("SSL_CERT_FILE");
    }
    if (candidate.empty()) {
        return true;
    }
    if (!isReadableRegularFile(std::filesystem::path(candidate))) {
        return false;
    }
    outPath = std::move(candidate);
    return true;
}

bool isCurlSslError(CURLcode code) noexcept {
    switch (code) {
    case CURLE_SSL_CONNECT_ERROR:
    case CURLE_PEER_FAILED_VERIFICATION:
    case CURLE_SSL_ENGINE_NOTFOUND:
    case CURLE_SSL_ENGINE_SETFAILED:
    case CURLE_SSL_CERTPROBLEM:
    case CURLE_SSL_CIPHER:
    case CURLE_SSL_CACERT_BADFILE:
    case CURLE_SSL_ISSUER_ERROR:
    case CURLE_SSL_PINNEDPUBKEYNOTMATCH:
    case CURLE_SSL_INVALIDCERTSTATUS:
        return true;
    default:
        return false;
    }
}

std::size_t writeCallback(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    const std::size_t total = size * nmemb;
    if (userdata != nullptr && ptr != nullptr) {
        static_cast<std::string*>(userdata)->append(ptr, total);
    }
    return total;
}

FetchResult fetchOnlineJson(const std::string& endpointUrl, std::string_view query) {
    if (endpointUrl.empty()) {
        return {FetchStatus::EmptyEndpoint, {}, 0};
    }

    const bool isHttps = endpointUrl.starts_with("https://") || endpointUrl.starts_with("HTTPS://");
    std::string caBundlePath;
    if (isHttps && !resolveCaBundle(caBundlePath)) {
        return {FetchStatus::SslError, {}, 0};
    }

    std::unique_ptr<CURL, CurlEasyDeleter> curl(curl_easy_init());
    if (!curl) {
        return {FetchStatus::NetworkError, {}, 0};
    }

    std::unique_ptr<char, CurlStringDeleter> escaped(
        curl_easy_escape(curl.get(), query.data(), static_cast<int>(query.size()))
    );
    if (!escaped) {
        return {FetchStatus::NetworkError, {}, 0};
    }

    const char sep = (endpointUrl.find('?') == std::string::npos) ? '?' : '&';
    const std::string fullUrl = endpointUrl + sep + "q=" + escaped.get()
                              + "&format=json&no_html=1&skip_disambig=1&t=eduschedule_agent";

    std::string body;
    curl_easy_setopt(curl.get(), CURLOPT_URL, fullUrl.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeCallback);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "EduSchedule-Agent/1.0");
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, 3000L);
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, 6000L);
    // Luôn giữ xác minh chứng chỉ TLS & hostname.
    curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYHOST, 2L);
    if (!caBundlePath.empty()) {
        curl_easy_setopt(curl.get(), CURLOPT_CAINFO, caBundlePath.c_str());
    }

    const CURLcode res = curl_easy_perform(curl.get());
    long status = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);

    if (res != CURLE_OK) {
        if (res == CURLE_OPERATION_TIMEDOUT) {
            return {FetchStatus::Timeout, {}, status};
        }
        if (isCurlSslError(res)) {
            return {FetchStatus::SslError, {}, status};
        }
        return {FetchStatus::NetworkError, {}, status};
    }
    if (status != 0 && (status < 200 || status >= 300)) {
        return {FetchStatus::HttpError, {}, status};
    }
    return {FetchStatus::Ok, std::move(body), status};
}

std::string readMockFile(const std::filesystem::path& path) {
    if (path.empty()) return {};
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    std::ostringstream ss;
    ss << file.rdbuf();
    return ss.str();
}

std::vector<std::string> tokenizeQuery(std::string_view query) {
    static const std::unordered_set<std::string> kStopWords = {
        "in", "of", "the", "for", "and", "or", "to", "a", "an", "on", "with", "by", "about"
    };
    const std::string lower = toLower(query);
    std::vector<std::string> tokens;
    std::string current;
    for (char ch : lower) {
        const unsigned char uc = static_cast<unsigned char>(ch);
        // Giữ nguyên mọi byte UTF-8 đa byte (>= 0x80) để không cắt nát từ khóa tiếng Việt có dấu.
        if (uc >= 0x80U || std::isalnum(uc) || ch == '+' || ch == '#') {
            current.push_back(ch);
        } else if (!current.empty()) {
            if (current.size() >= 2 && !kStopWords.contains(current)) {
                tokens.push_back(current);
            }
            current.clear();
        }
    }
    if (!current.empty() && current.size() >= 2 && !kStopWords.contains(current)) {
        tokens.push_back(current);
    }
    return tokens;
}

void appendUniqueItem(std::vector<SearchItem>& out, std::unordered_set<std::string>& seenUrls, SearchItem item) {
    item.title = trim(item.title);
    item.url = trim(item.url);
    item.snippet = trim(item.snippet);
    if (item.title.empty() && item.snippet.empty()) {
        return;
    }
    if (!item.url.empty()) {
        const std::string key = toLower(item.url);
        if (!seenUrls.insert(key).second) {
            return;
        }
    }
    out.push_back(std::move(item));
}

void collectRelatedTopics(const nlohmann::json& topics,
                          std::vector<SearchItem>& all,
                          std::unordered_set<std::string>& seenUrls,
                          int depth = 0) {
    if (!topics.is_array() || depth > 4) return;
    for (const auto& topic : topics) {
        if (!topic.is_object()) continue;
        if (topic.contains("Topics") && topic["Topics"].is_array()) {
            collectRelatedTopics(topic["Topics"], all, seenUrls, depth + 1);
            continue;
        }
        const std::string text = trim(topic.value("Text", ""));
        const std::string url = trim(topic.value("FirstURL", ""));
        if (text.empty() || url.empty()) continue;

        std::string title = text;
        const auto dashPos = text.find(" - ");
        if (dashPos != std::string::npos && dashPos > 0) {
            title = trim(std::string_view(text).substr(0, dashPos));
        } else if (title.size() > 80) {
            title = title.substr(0, 80);
        }
        appendUniqueItem(all, seenUrls, {std::move(title), url, text});
    }
}

std::vector<SearchItem> extractItems(const nlohmann::json& j,
                                     std::string_view query,
                                     std::size_t limit,
                                     bool requireRelevanceMatch) {
    std::vector<SearchItem> all;
    std::unordered_set<std::string> seenUrls;

    // 1. Cấu trúc SearXNG / Mock JSON chuẩn: {"results": [{"title", "url", "snippet"|"content"}]}
    const nlohmann::json* arr = nullptr;
    if (j.is_array()) {
        arr = &j;
    } else if (j.is_object() && j.contains("results") && j["results"].is_array()) {
        arr = &j["results"];
    }

    if (arr != nullptr) {
        for (const auto& item : *arr) {
            if (!item.is_object()) continue;
            SearchItem s;
            s.title = trim(item.value("title", ""));
            s.url = trim(item.value("url", ""));
            s.snippet = trim(item.value("snippet", item.value("content", "")));
            appendUniqueItem(all, seenUrls, std::move(s));
        }
    }

    // 2. Cấu trúc DuckDuckGo Instant Answer API: Heading, AbstractText, AbstractURL, AbstractSource, RelatedTopics (+ lồng nhau)
    if (j.is_object()) {
        const std::string abstractText = trim(j.value("AbstractText", ""));
        const std::string abstractUrl = trim(j.value("AbstractURL", ""));
        const std::string abstractSource = trim(j.value("AbstractSource", ""));
        if (!abstractText.empty()) {
            std::string heading = trim(j.value("Heading", ""));
            if (heading.empty()) heading = std::string(query);
            if (!abstractSource.empty() && toLower(heading).find(toLower(abstractSource)) == std::string::npos) {
                heading += " (" + abstractSource + ")";
            }
            appendUniqueItem(all, seenUrls, {std::move(heading), abstractUrl, abstractText});
        }
        if (j.contains("RelatedTopics") && j["RelatedTopics"].is_array()) {
            collectRelatedTopics(j["RelatedTopics"], all, seenUrls);
        }
    }

    if (all.empty()) return {};

    const std::string qLower = toLower(query);
    const auto tokens = tokenizeQuery(query);

    struct ScoredItem {
        std::size_t originalIndex = 0;
        int score = 0;
    };
    std::vector<ScoredItem> scored;
    scored.reserve(all.size());
    for (std::size_t i = 0; i < all.size(); ++i) {
        const std::string haystack = toLower(all[i].title + " " + all[i].snippet + " " + all[i].url);
        int score = 0;
        if (!qLower.empty() && haystack.find(qLower) != std::string::npos) {
            score += 100;
        }
        for (const auto& tok : tokens) {
            if (haystack.find(tok) != std::string::npos) {
                score += 10;
            }
        }
        if (score > 0 || !requireRelevanceMatch) {
            scored.push_back({i, score});
        }
    }

    if (!scored.empty()) {
        std::stable_sort(scored.begin(), scored.end(), [](const ScoredItem& a, const ScoredItem& b) {
            return a.score > b.score;
        });
        std::vector<SearchItem> matched;
        matched.reserve(std::min(limit, scored.size()));
        for (std::size_t i = 0; i < scored.size() && matched.size() < limit; ++i) {
            matched.push_back(std::move(all[scored[i].originalIndex]));
        }
        return matched;
    }

    return {};
}

std::string reasonFromFetch(FetchStatus status) {
    switch (status) {
    case FetchStatus::EmptyEndpoint: return "offline_mode";
    case FetchStatus::SslError:      return "ssl_error";
    case FetchStatus::Timeout:       return "timeout";
    case FetchStatus::NetworkError:  return "network_error";
    case FetchStatus::HttpError:     return "http_error";
    case FetchStatus::Ok:            return "empty_api_result";
    }
    return "network_error";
}

} // namespace

WebSearchTool::WebSearchTool(std::filesystem::path mockJsonPath, std::string endpointUrl)
    : mockJsonPath_(std::move(mockJsonPath)), endpointUrl_(std::move(endpointUrl)) {}

std::string_view WebSearchTool::name() const noexcept {
    return "web_search";
}

std::string_view WebSearchTool::description() const noexcept {
    if (mockJsonPath_.empty()) {
        return "Search for live study references via DuckDuckGo Instant Answer API. "
               "Input: plain query or JSON {\"query\": \"...\", \"limit\": 3}.";
    }
    return "Search study references via DuckDuckGo Instant Answer API (or compatible JSON endpoint) "
           "with offline mock JSON fallback. Input: plain query or JSON {\"query\": \"...\", \"limit\": 3}.";
}

std::string_view WebSearchTool::schema() const noexcept {
    return R"({
  "type": "object",
  "required": ["query"],
  "properties": {
    "query": {"type": "string", "minLength": 1},
    "limit": {"type": "integer", "minimum": 1, "maximum": 10}
  }
})";
}

ToolResult WebSearchTool::execute(std::string_view input) {
    const std::string trimmed = trim(input);
    if (trimmed.empty()) {
        return {false, "Error: Search query cannot be empty."};
    }

    std::string query = trimmed;
    std::size_t limit = 3;

    if (trimmed.starts_with('{')) {
        const auto req = nlohmann::json::parse(trimmed, nullptr, false);
        if (req.is_discarded() || !req.is_object()) {
            return {false, "Error: Invalid JSON input for web_search."};
        }
        if (!req.contains("query") || !req["query"].is_string()) {
            return {false, "Error: Search field 'query' must be a non-empty string."};
        }
        query = trim(req["query"].get<std::string>());
        if (req.contains("limit")) {
            if (!req["limit"].is_number_integer()) {
                return {false, "Error: Search field 'limit' must be an integer between 1 and 10."};
            }
            const int reqLimit = req["limit"].get<int>();
            if (reqLimit < 1) {
                return {false, "Error: Search field 'limit' must be >= 1."};
            }
            limit = static_cast<std::size_t>(std::min(reqLimit, 10));
        }
    }

    if (query.empty()) {
        return {false, "Error: Search field 'query' cannot be empty."};
    }

    std::vector<SearchItem> results;
    std::string sourceLabel = "online";
    std::string fallbackReason;

    // Bước 1: Truy vấn trực tuyến qua libcurl (DuckDuckGo Instant Answer API / endpoint tương thích)
    const FetchResult liveFetch = fetchOnlineJson(endpointUrl_, query);
    if (liveFetch.status == FetchStatus::Ok) {
        if (liveFetch.body.empty()) {
            fallbackReason = "empty_api_result";
        } else {
            const auto liveJson = nlohmann::json::parse(liveFetch.body, nullptr, false);
            if (liveJson.is_discarded()) {
                fallbackReason = "invalid_json";
            } else {
                results = extractItems(liveJson, query, limit, false);
                if (results.empty()) {
                    fallbackReason = "empty_api_result";
                }
            }
        }
    } else {
        fallbackReason = reasonFromFetch(liveFetch.status);
    }

    // Bước 2: Dự phòng đọc Mock JSON (chỉ trả tài liệu liên quan tới truy vấn)
    if (results.empty() && !mockJsonPath_.empty()) {
        const std::string mockRaw = readMockFile(mockJsonPath_);
        if (!mockRaw.empty()) {
            const auto mockJson = nlohmann::json::parse(mockRaw, nullptr, false);
            if (!mockJson.is_discarded()) {
                results = extractItems(mockJson, query, limit, true);
                if (!results.empty()) {
                    sourceLabel = "mock_fallback";
                }
            }
        }
    }

    if (results.empty()) {
        std::ostringstream err;
        err << "No web search results found for query: " << query
            << " (status=" << fallbackReason << ")";
        return {false, err.str()};
    }

    std::ostringstream out;
    out << "[web_search source=" << sourceLabel;
    if (sourceLabel == "mock_fallback" && !fallbackReason.empty()) {
        out << " fallback_reason=" << fallbackReason;
    }
    out << " count=" << results.size() << "]\n";
    for (std::size_t i = 0; i < results.size(); ++i) {
        out << (i + 1) << ". " << results[i].title << "\n";
        if (!results[i].url.empty()) {
            out << "   URL: " << results[i].url << "\n";
        }
        if (!results[i].snippet.empty()) {
            out << "   Snippet: " << results[i].snippet << "\n";
        }
    }
    return {true, out.str()};
}

} // namespace edu_schedule
