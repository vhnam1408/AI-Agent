#pragma once

#include "../agent/Tool.h"
#include "../models/TaskRepository.h"
#include "ScheduleProposalStore.h"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string_view>

namespace edu_schedule {

// Tool 8 xuất lịch học chuẩn RFC 5545 (.ics), hỗ trợ cả 2 nguồn:
// - Truyền trực tiếp mảng "events" trong JSON.
// - Xuất trực tiếp từ lịch thật trong ScheduleProposalStore (kết hợp ITaskRepository
//   để lấy tiêu đề/môn học và WebSearchTool để đính kèm link tài liệu tham khảo).
class ICSExporterTool final : public ITool {
public:
    explicit ICSExporterTool(
        std::filesystem::path defaultOutputPath = "schedule_output.ics",
        std::shared_ptr<ITool> webSearchTool = nullptr,
        std::shared_ptr<const ScheduleProposalStore> proposalStore = nullptr,
        std::shared_ptr<const ITaskRepository> taskRepository = nullptr,
        std::chrono::minutes displayUtcOffset = std::chrono::hours{7}
    );

    [[nodiscard]] std::string_view name() const noexcept override;
    [[nodiscard]] std::string_view description() const noexcept override;
    [[nodiscard]] ToolResult execute(std::string_view input) override;

private:
    std::filesystem::path defaultOutputPath_;
    std::shared_ptr<ITool> webSearchTool_;
    std::shared_ptr<const ScheduleProposalStore> proposalStore_;
    std::shared_ptr<const ITaskRepository> taskRepository_;
    std::chrono::minutes displayUtcOffset_{std::chrono::hours{7}};
};

using IcsExporterTool = ICSExporterTool;

} // namespace edu_schedule
