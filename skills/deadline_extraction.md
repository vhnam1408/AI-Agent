# Skill: Deadline & Course Extraction from Syllabus & Notices

## 1. Mục đích
Hướng dẫn AI Agent đọc hiểu đề cương môn học, thông báo bài tập hoặc ảnh thời khóa biểu để:
1. Nhận diện chính xác tên môn, mã học phần (vd: `CSC10003`, `CSC10004`).
2. Trích xuất hạn chót (Deadline) cụ thể, phân biệt giữa thời điểm nộp bài và thời điểm thi cử.
3. Nhận diện khung giờ học cố định (FixedEvent) để tránh xếp lịch học trùng lấn.

---

## 2. Quy tắc an toàn trích xuất (Safety & Grounding Rules)
- **Không tự bịa đặt ngày tháng:** Nếu thông báo chỉ ghi "thứ Sáu tuần tới" mà không rõ ngày/tháng/năm cụ thể, Agent phải yêu cầu người dùng xác nhận thay vì tự suy đoán.
- **Quy chuẩn định dạng thời gian:** Mọi mốc thời gian phải được chuẩn hóa sang định dạng ISO 8601 (`YYYY-MM-DDTHH:MM:SS`) theo múi giờ địa phương (mặc định UTC+07).
- **Phân tách rõ ràng các thực thể:**
  - `Task`: Công việc sinh viên cần tự chủ động hoàn thành trước deadline (bài tập, đồ án, ôn tập).
  - `FixedEvent`: Lịch cố định không được phép dời (giờ lên lớp, ca thi, lịch hội thảo).

---

## 3. Cách gọi Tool: `task_manager` hoặc `task_lookup`

### Cú pháp tạo Task mới sau khi trích xuất:
```json
{
  "action": "add",
  "task": {
    "id": "assignment_oop_01",
    "title": "Nộp bài thực hành Tuần 3 - Con trỏ thông minh",
    "course_id": "CSC10003",
    "estimated_minutes": 180,
    "priority": "High"
  }
}
```

### Các trường hợp cần hỏi lại (Needs Confirmation):
1. Thời gian mơ hồ: "Tuần sau nộp", "Cuối tháng này".
2. Thiếu năm học hoặc học kỳ: Ví dụ chỉ ghi "ngày 15/10".
3. Phát hiện xung đột lịch: Hai môn trùng giờ thi hoặc trùng deadline sát nút.
