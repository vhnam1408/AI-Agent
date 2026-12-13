#pragma once

#include "../agent/Tool.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace edu_schedule {

// Tool "web_search": truy vấn DuckDuckGo/SearXNG qua libcurl (RAII) và tự động
// fallback sang tệp Mock JSON offline khi mất mạng hoặc API không phản hồi.
class WebSearchTool final : public ITool {
public:
    explicit WebSearchTool(
        std::filesystem::path mockJsonPath = "assets/mock_web_search.json",
        std::string endpointUrl = "https://api.duckduckgo.com/"
    );

    [[nodiscard]] std::string_view name() const noexcept override;
    [[nodiscard]] std::string_view description() const noexcept override;
    [[nodiscard]] ToolResult execute(std::string_view input) override;

private:
    std::filesystem::path mockJsonPath_;
    std::string endpointUrl_;
};

} // namespace edu_schedule
