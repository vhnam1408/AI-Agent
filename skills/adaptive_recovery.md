# Skill: Adaptive Schedule Recovery & Progress Compensation

## 1. Mục đích
Hướng dẫn AI Agent xử lý các tình huống sinh viên bị trễ tiến độ:
1. Người học bị lỡ một phiên học đã lên lịch (`Missed` session).
2. Nhiệm vụ kéo dài hơn dự kiến ban đầu (`remainingMinutes` vượt dự tính).
3. Đột xuất có sự kiện bận khẩn cấp cần dời lịch học.

---

## 2. Nguyên tắc phục hồi thích nghi (Adaptive Recovery Rules)
- **Không tự ý sửa Deadline chính thức:** Deadline bài tập là bất biến. Khi phục hồi, hệ thống chỉ sắp xếp lại các phiên học cá nhân (`StudySession`), không được tự động lùi hạn nộp chính thức.
- **Quy trình Preview -> Confirm -> Commit:**
  - Tạo bản xem trước (Proposal Preview) nêu rõ: Phiên học nào bị dời, dời sang thời điểm nào, môn nào có nguy cơ trễ hạn.
  - Chỉ khi người dùng đồng ý mới ghi đè vào cơ sở dữ liệu (`Commit`).
- **Ưu tiên nhiệm vụ gắt gao (EDF - Earliest Deadline First):**
  - Task có deadline gần nhất và độ chùng (Slack) thấp nhất phải được xếp lịch bù trước tiên.
- **Tuân thủ khung giờ học an toàn:** Mọi phiên bù chỉ được xếp trong khung giờ 08:00 - 22:00, không được lấn vào giờ ngủ.

---

## 3. Phối hợp Tool
1. Dùng `task_manager` để cập nhật trạng thái `Missed` hoặc tăng `remaining_minutes`.
2. Dùng `schedule_solver` với cờ recovery để sinh phương án bù giờ:
   ```json
   {
     "action": "preview_recovery",
     "missed_session_id": "session_oop_03"
   }
   ```
3. Trình bày rõ lý do và sự đánh đổi (trade-offs) cho người học trước khi chốt lịch mới.
