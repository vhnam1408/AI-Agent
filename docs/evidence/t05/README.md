# Minh chứng T05

Nhánh kiểm thử `integrate/demo-nam` được tạo từ `integrate/demo` tại `f27ebdf`. Bản Windows Release được dựng bằng MSYS2 UCRT64 GCC 16.1 và Ninja. Kết quả dưới đây được ghi từ thay đổi trong working tree.

| Yêu cầu | Kết quả | Minh chứng |
|---|---|---|
| Deadline mơ hồ | `thứ Sáu tuần sau` để trống ngày và giờ, hiện cảnh báo. Thử lưu khi chưa điền đủ và xác nhận số task trong SQLite giữ nguyên. | [Ảnh](deadline-ambiguous.png), [log](web-ui.log) |
| Deadline ISO | Fixture trả `date_text=2026-12-2`. Web UI vẫn hiện `2026-12-24` theo bằng chứng nguồn. Sau khi người dùng xác nhận `17:00`, SQLite trả lại `2026-12-24T10:00:00Z`. | [Ảnh](deadline-iso.png), [log Web UI](iso-ui.log), [CTest deadline](deadline-tests.log) |
| Xóa task có phụ thuộc | UI nêu tên nhiệm vụ phụ thuộc và API trả `TASK_IN_USE`. Tiếp tục lập lịch được. Xóa thành công sau khi gỡ phụ thuộc. | [Ảnh](task-delete-blocked.png), [log Web UI](delete-ui.log), [CTest SQLite](ctest.log) |
| Khởi động lại | `SETUP → START → STOP → START` thành công trên `8765`. Health check đúng dịch vụ ở cả hai lần chạy và cổng được giải phóng sau `STOP`. | [Log vòng đời](windows-lifecycle.log) |
| Tìm kiếm thật | Bấm **Tìm tài liệu web** trong **Trợ lý AI** để chạy từ khóa `Binary search algorithm`. DuckDuckGo trả `source=online` và URL nguồn. | [Ảnh](web-search-online.png), [log tìm kiếm thật](web-search-online.log) |
| Mất kết nối Internet | Mô phỏng lỗi kết nối HTTPS cho riêng server kiểm thử. Web UI báo lỗi và không hiển thị kết quả mẫu. | [Ảnh](web-search-offline.png), [log mất kết nối](web-search-offline.log) |
| R06 chống lặp | `r06_deterministic` PASS, 31 ca kiểm thử tự động đạt. `r06_cli_skill_paths` cũng PASS. | [Log CTest](ctest.log) |

Hai ca deadline dùng fixture HTTP tương thích Ollama để cố định phản hồi mô hình. Chromium chạy Web UI thật, API C++ thật và một SQLite cục bộ trong checkout kiểm thử. Ca tìm kiếm online gọi DuckDuckGo thật. Ca offline dùng proxy trỏ tới cổng cục bộ đã đóng để tạo lỗi kết nối, không đổi cấu hình mạng của máy.

Khi kiểm tra thủ công với Wi-Fi đã tắt, lượt tìm `Binary search algorithm` mới hiển thị thông báo kiểm tra kết nối Internet mà không trả thêm tài liệu. [Ảnh kiểm thử tắt Wi-Fi](web-search-wifi-off-manual.png)
