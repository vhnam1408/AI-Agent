# Skill: Task Decomposition & Auto-Study Workspace Bootstrapper

## 1. Mục đích
Hướng dẫn AI Agent nhận diện một mục tiêu hoặc nhiệm vụ lớn trong học tập (đồ án môn học, bài tập lớn, bài thực hành lab, tiểu luận nghiên cứu) để:
1. Phân rã thành các giai đoạn và nhiệm vụ con (Subtasks) có cấu trúc, có thời lượng dự kiến và quan hệ phụ thuộc trước-sau (DAG).
2. Tự động khởi tạo không gian làm việc học tập (Auto-Study Workspace Scaffold) với cấu trúc thư mục chuẩn và các tệp mẫu (Boilerplate).

---

## 2. Quy tắc phân rã (Decomposition Guidelines)
- **Không tự phân rã tùy tiện:** Chỉ kích hoạt phân rã khi nhận diện được nhiệm vụ lớn cần chia nhỏ theo lộ trình (thời lượng $\ge$ 90 phút hoặc có tính chất đồ án/bài tập lớn).
- **Chọn đúng mẫu phân rã (Pattern):**
  - `software_project`: Dành cho đồ án lập trình, phần mềm, môn OOP, CSDL, Mạng máy tính. Gồm 5 bước: *Phân tích yêu cầu -> Thiết kế kiến trúc & UML -> Cài đặt mã nguồn -> Kiểm thử đơn vị & tích hợp -> Hoàn thiện báo cáo*.
  - `lab_assignment`: Dành cho bài thực hành phòng máy, bài lab tuần. Gồm 4 bước: *Chuẩn bị lý thuyết -> Cài đặt bài tập lab -> Kiểm thử & đối chiếu -> Viết báo cáo & nộp bài*.
  - `research_essay`: Dành cho tiểu luận, nghiên cứu học thuật, môn lý luận/đại cương. Gồm 4 bước: *Thu thập tài liệu -> Lập dàn ý -> Viết bản thảo -> Rà soát trích dẫn*.
  - `custom`: Dành cho các nhiệm vụ cụ thể mà người dùng đã chỉ định danh sách các bước thực hiện.

---

## 3. Cách gọi Tool: `task_decomposer`

### Tham số đầu vào (JSON)
| Trường | Kiểu | Bắt buộc | Mô tả |
| :--- | :---: | :---: | :--- |
| `task_id` | string | Có | Mã định danh nhiệm vụ cha (vd: `proj_oop_01`) |
| `title` | string | Không | Tiêu đề chi tiết bài tập / đồ án |
| `course_id` | string | Không | Mã môn học (vd: `CSC10003`) |
| `pattern` | string | Không | `software_project` (mặc định), `lab_assignment`, `research_essay`, hoặc `custom` |
| `estimated_minutes` | int | Không | Tổng thời lượng ước tính (phút, mặc định 120) |
| `deadline` | string | Không | Hạn nộp theo chuẩn ISO 8601 |
| `bootstrap_workspace` | bool | Không | `true` để tự động tạo cấu trúc folder & file mẫu |
| `custom_steps` | array | Không | Danh sách tên các bước nếu `pattern` là `custom` |
| `reference_links` | array | Không | Danh sách liên kết tài liệu tham khảo đã kiểm chứng |

### Ví dụ gọi Tool
```json
{
  "task_id": "oop_final_project",
  "title": "Xây dựng Trợ lý học tập AI-Agent C++",
  "course_id": "CSC10003",
  "pattern": "software_project",
  "estimated_minutes": 600,
  "bootstrap_workspace": true,
  "reference_links": [
    "https://en.cppreference.com/w/cpp/23",
    "https://github.com/nlohmann/json"
  ]
}
```

---

## 4. Cấu trúc Workspace tự động tạo ra
Khi `bootstrap_workspace: true`, thư mục `<workspaceRoot>/<courseId>/<taskId>/` sẽ được tạo:
```text
<courseId>/<taskId>/
├── README.md               # Bảng tiến độ các subtask, checklist và hướng dẫn
├── docs/
│   ├── requirements.md     # Mục tiêu học tập và Definition of Done (DoD)
│   └── references.md       # Danh mục tài liệu tham khảo kèm liên kết
├── src/
│   └── main.cpp            # Mã nguồn khung khởi đầu (Starter code)
├── tests/                  # Thư mục chứa các tệp kiểm thử
└── reports/
    └── final_report.md     # Khung sườn báo cáo bài tập lớn / đồ án
```
