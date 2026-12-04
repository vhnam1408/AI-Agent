#include "agent/SkillLoader.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <system_error>
#include <unordered_set>

namespace edu_schedule {

namespace {

// Kiểm tra xem tên file có kết thúc bằng đuôi .md hay không
bool hasMarkdownExtension(std::string_view name) noexcept {
    constexpr std::string_view ext = ".md";
    return name.size() >= ext.size() &&
           name.compare(name.size() - ext.size(), ext.size(), ext) == 0;
}

std::string asciiToLower(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (unsigned char ch : text) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

std::string trimCopy(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return std::string(text.substr(first, last - first + 1));
}

void appendCommaSeparated(std::string_view csv, std::vector<std::string>& out) {
    std::size_t start = 0;
    while (start < csv.size()) {
        const auto comma = csv.find(',', start);
        const auto token = trimCopy(csv.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start));
        if (!token.empty()) {
            out.push_back(asciiToLower(token));
        }
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
}

std::vector<std::string> collectKeywordsForSkill(const Skill& skill) {
    std::vector<std::string> keywords;

    // 1. Đọc từ khóa khai báo trong file Markdown (nếu có dòng "Keywords: ..." hoặc "<!-- keywords: ... -->")
    std::istringstream stream(skill.content);
    std::string line;
    int scannedLines = 0;
    while (scannedLines < 20 && std::getline(stream, line)) {
        ++scannedLines;
        const std::string lowerLine = asciiToLower(trimCopy(line));
        constexpr std::string_view prefixPlain = "keywords:";
        constexpr std::string_view prefixHtml = "<!-- keywords:";
        if (lowerLine.starts_with(prefixPlain)) {
            appendCommaSeparated(std::string_view(lowerLine).substr(prefixPlain.size()), keywords);
        } else if (lowerLine.starts_with(prefixHtml)) {
            auto rest = std::string_view(lowerLine).substr(prefixHtml.size());
            if (const auto endPos = rest.find("-->"); endPos != std::string_view::npos) {
                rest = rest.substr(0, endPos);
            }
            appendCommaSeparated(rest, keywords);
        }
    }

    // 2. Bổ sung bộ từ khóa mặc định theo tên skill chuẩn của hệ thống
    static const std::unordered_map<std::string, std::vector<std::string>> kDefaultKeywords = {
        {"task_decomposition.md", {
            "decompose", "decomposition", "subtask", "subtasks", "workspace", "bootstrap",
            "phan ra", "chia nho", "do an", "bai tap lon",
            "phân rã", "chia nhỏ", "đồ án", "bài tập lớn"
        }},
        {"deadline_extraction.md", {
            "deadline", "syllabus", "extract", "timetable", "fixedevent",
            "han chot", "han nop", "de cuong", "thoi khoa bieu", "trich xuat",
            "hạn chót", "hạn nộp", "đề cương", "thời khóa biểu", "trích xuất"
        }},
        {"adaptive_recovery.md", {
            "recovery", "missed", "reschedule", "compensate", "behind",
            "tre tien do", "lo phien", "phuc hoi", "doi lich", "bu gio",
            "trễ tiến độ", "lỡ phiên", "phục hồi", "dời lịch", "bù giờ"
        }},
        {"study_habits_optimization.md", {
            "habit", "habits", "burnout", "pomodoro", "cognitive", "workload", "ergonomic",
            "qua tai", "thoi quen", "nghi ngoi", "gio vang",
            "quá tải", "thói quen", "nghỉ ngơi", "giờ vàng"
        }},
    };

    if (const auto it = kDefaultKeywords.find(skill.name); it != kDefaultKeywords.end()) {
        keywords.insert(keywords.end(), it->second.begin(), it->second.end());
    }

    // Loại bỏ từ khóa trùng lặp
    std::unordered_set<std::string> seen;
    std::vector<std::string> unique;
    unique.reserve(keywords.size());
    for (auto& kw : keywords) {
        if (!kw.empty() && seen.insert(kw).second) {
            unique.push_back(std::move(kw));
        }
    }
    return unique;
}

} // namespace

SkillLoader::SkillLoader(std::filesystem::path skillDirectory)
    : skillDirectory_(std::move(skillDirectory)) {}

std::optional<Skill> SkillLoader::load(std::string_view filename) const {
    if (filename.empty()) {
        return std::nullopt;
    }

    // 1. Chỉ nhận tệp có phần mở rộng .md
    if (!hasMarkdownExtension(filename)) {
        return std::nullopt;
    }

    // 2. Chặn Path Traversal: filename không được chứa ký tự phân tách đường dẫn hoặc ".."
    if (filename.find("..") != std::string_view::npos ||
        filename.find('/') != std::string_view::npos ||
        filename.find('\\') != std::string_view::npos) {
        return std::nullopt;
    }

    // 3. Kiểm tra tính hợp lệ của thư mục gốc
    std::error_code ec;
    if (!std::filesystem::exists(skillDirectory_, ec) ||
        !std::filesystem::is_directory(skillDirectory_, ec)) {
        return std::nullopt;
    }

    // 4. Xác định đường dẫn đầy đủ và kiểm tra giới hạn trong skillDirectory_
    const auto targetPath = skillDirectory_ / filename;
    const auto canonicalBase = std::filesystem::weakly_canonical(skillDirectory_, ec);
    if (ec) return std::nullopt;

    const auto canonicalTarget = std::filesystem::weakly_canonical(targetPath, ec);
    if (ec) return std::nullopt;

    const auto baseStr = canonicalBase.lexically_normal().string();
    const auto targetStr = canonicalTarget.lexically_normal().string();

    if (!targetStr.starts_with(baseStr)) {
        return std::nullopt; // Thoát ra ngoài phạm vi thư mục cho phép
    }

    // 5. Kiểm tra tệp tồn tại và là tệp thông thường (regular file)
    if (!std::filesystem::is_regular_file(canonicalTarget, ec) || ec) {
        return std::nullopt;
    }

    // 6. Đọc nội dung tệp
    std::ifstream file(canonicalTarget, std::ios::in | std::ios::binary);
    if (!file.is_open()) {
        return std::nullopt;
    }

    std::ostringstream buffer;
    buffer << file.rdbuf();
    if (!file.good() && !file.eof()) {
        return std::nullopt;
    }

    Skill skill;
    skill.name = std::string(filename);
    skill.content = buffer.str();
    skill.source = canonicalTarget;

    return skill;
}

std::unordered_map<std::string, Skill> SkillLoader::loadAll() const {
    std::unordered_map<std::string, Skill> result;

    std::error_code ec;
    if (!std::filesystem::exists(skillDirectory_, ec) ||
        !std::filesystem::is_directory(skillDirectory_, ec)) {
        return result; // Thư mục không tồn tại hoặc không đọc được -> trả về map rỗng
    }

    for (const auto& entry : std::filesystem::directory_iterator(skillDirectory_, ec)) {
        if (ec) break;

        const auto& path = entry.path();
        if (entry.is_regular_file(ec) && !ec && path.extension() == ".md") {
            const std::string filename = path.filename().string();
            auto loaded = load(filename);
            if (loaded.has_value()) {
                result.emplace(filename, std::move(*loaded));
            }
        }
    }

    return result;
}

std::vector<Skill> SkillLoader::selectSkills(std::string_view query, std::size_t maxResults) const {
    if (maxResults == 0 || trimCopy(query).empty()) {
        return {};
    }

    const std::string lowerQuery = asciiToLower(query);
    auto allSkills = loadAll();

    struct ScoredSkill {
        Skill skill;
        std::size_t hits = 0;
        std::size_t matchedChars = 0;
    };

    std::vector<ScoredSkill> matches;
    for (auto& [name, skill] : allSkills) {
        (void)name;
        const auto keywords = collectKeywordsForSkill(skill);
        std::size_t hits = 0;
        std::size_t matchedChars = 0;
        for (const auto& kw : keywords) {
            if (lowerQuery.find(kw) != std::string::npos) {
                ++hits;
                matchedChars += kw.size();
            }
        }
        if (hits > 0) {
            matches.push_back({std::move(skill), hits, matchedChars});
        }
    }

    std::sort(matches.begin(), matches.end(), [](const ScoredSkill& a, const ScoredSkill& b) {
        if (a.hits != b.hits) return a.hits > b.hits;
        if (a.matchedChars != b.matchedChars) return a.matchedChars > b.matchedChars;
        return a.skill.name < b.skill.name;
    });

    if (matches.size() > maxResults) {
        matches.resize(maxResults);
    }

    std::vector<Skill> selected;
    selected.reserve(matches.size());
    for (auto& entry : matches) {
        selected.push_back(std::move(entry.skill));
    }
    return selected;
}

} // namespace edu_schedule
