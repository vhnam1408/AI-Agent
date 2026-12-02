# Skill: Study Habits & Cognitive Load Optimization

## 1. Mục đích
Hướng dẫn AI Agent tư vấn thói quen học tập khoa học và tối ưu tải học (Workload):
1. Đảm bảo giới hạn giờ học tối đa trong một ngày (không quá 8 tiếng tự học/ngày).
2. Xen kẽ các khoảng nghỉ ngắn (Pomodoro hoặc Buffer Time) giữa các phiên học liên tiếp.
3. Cảnh báo quá tải (Burnout Warning) khi tổng tải học trong tuần vượt ngưỡng an toàn.

---

## 2. Quy tắc công thái học & Nhịp sinh học (Ergonomic Constraints)
- **Khung giờ vàng (Gold Window):** Khuyến khích xếp các môn cần tư duy thuật toán cao (OOP, Toán rời rạc, CSDL) vào khung giờ 08:30 - 11:30 hoặc 14:00 - 17:00.
- **Giới hạn thời lượng phiên:** Mỗi phiên học đơn lẻ (`StudySession`) không nên vượt quá 120 phút. Nếu một task cần 180 phút, chia thành 2 phiên 90 phút có khoảng nghỉ 15-30 phút ở giữa.
- **Giờ nghỉ ngơi bắt buộc:** Sau 22:00 tối là giờ nghỉ ngơi và ngủ; tuyệt đối không xếp lịch học tự động trong khung 22:00 - 08:00 hôm sau.

---

## 3. Ứng dụng khi gọi Tool
Khi Agent chuẩn bị dữ liệu cho `schedule_solver`, cần kiểm tra các chỉ số:
- Nếu sinh viên yêu cầu học 10 tiếng liên tục trong một ngày, Agent phải đưa ra cảnh báo quá tải (Burnout Warning) và gợi ý phân bổ giãn cách sang các ngày kế tiếp.
