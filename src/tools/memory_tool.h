#pragma once

#include "../agent/Tool.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace edu_schedule {

// Lớp cơ sở quản lý kết nối SQLite, bật PRAGMA foreign_keys = ON và khởi tạo 5 bảng chuẩn.
class MemoryToolBase {
public:
    explicit MemoryToolBase(std::filesystem::path dbPath = "eduschedule.db");
    virtual ~MemoryToolBase() = default;

    // Khởi tạo toàn bộ bảng SQLite theo schema đã thiết kế ở TASK-04
    [[nodiscard]] bool initializeDatabase(std::string* errorMessage = nullptr);

    // Kiểm tra một bảng đã tồn tại trong file SQLite hay chưa (phục vụ kiểm thử)
    [[nodiscard]] bool hasTable(std::string_view tableName) const;

protected:
    std::filesystem::path dbPath_;
};

// Tool "memory_save": lưu ghi chú học tập (văn bản thuần hoặc JSON) vào SQLite.
class MemorySaveTool final : public ITool, public MemoryToolBase {
public:
    explicit MemorySaveTool(std::filesystem::path dbPath = "eduschedule.db");

    [[nodiscard]] std::string_view name() const noexcept override;
    [[nodiscard]] std::string_view description() const noexcept override;
    [[nodiscard]] ToolResult execute(std::string_view input) override;
};

// Tool "memory_search": tìm kiếm ký ức học tập trong SQLite theo từ khóa (chuỗi thuần hoặc JSON).
class MemorySearchTool final : public ITool, public MemoryToolBase {
public:
    explicit MemorySearchTool(std::filesystem::path dbPath = "eduschedule.db");

    [[nodiscard]] std::string_view name() const noexcept override;
    [[nodiscard]] std::string_view description() const noexcept override;
    [[nodiscard]] ToolResult execute(std::string_view input) override;
};

} // namespace edu_schedule
