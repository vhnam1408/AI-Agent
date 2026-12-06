# R05 — CLI lập lịch và kiểm thử

Đọc [tài liệu bàn giao R01/R05/R06](../../docs/R01-R05-R06.md) để xem trạng thái nghiệm thu và lệnh tái lập. Minh chứng `docs/evidence/r01-r05-r06/` chỉ giữ local, không thuộc commit bàn giao.
`--schedule` là một nhánh của executable `ai_agent` hiện có. Hỏi đáp `--text/--image`
và calculator `--agent --goal` vẫn dùng cách gọi cũ.

## Chạy từ CLI

```text
ai_agent --schedule --model qwen3-vl:4b-instruct --url http://127.0.0.1:11434 --request request.json --output first.json
ai_agent --schedule --model qwen3-vl:4b-instruct --url http://127.0.0.1:11434 --resume first.json --answers answers.json --output second.json
ai_agent --schedule --model qwen3-vl:4b-instruct --resume first.json --cancel --output cancelled.json
```

Đường dẫn ảnh tương đối tính từ file request. Binary ngoài cây source cần thêm
`--skills-dir PATH_TO_REPO/skills`. `--vision-model TAG` chỉ cần khi muốn extraction
ảnh dùng model khác Agent; mặc định cùng `--model` xử lý cả hai bước.
R05 gửi `think=false` để lấy JSON trực tiếp. Các nhánh Client/R06 cũ giữ mặc định
model vì tùy chọn này là nullopt nếu không được đặt.

Request ví dụ (Unix seconds là UTC; giờ học mặc định của module là 08:00–22:00 UTC+07):

```json
{
  "source_id": "syllabus-1",
  "text": "Nộp Báo cáo OOP ngày 10/12 lúc 17:00.",
  "task_details": [{"item_index": 0, "id": "T1", "estimated_minutes": 180}],
  "now_utc_seconds": 1796864400,
  "planning_end_utc_seconds": 1796878800,
  "current_schedule": {"fixed_events": [], "study_sessions": []}
}
```

Có thể thay `text` bằng `image` (PNG/JPEG/WebP) hoặc cung cấp text kèm ảnh.
Extractor giữ schema sáu field đã có, **không tự trích thời lượng**. Phút công việc
được người dùng cung cấp qua task_details; thiếu thì trả needs_input.
Task dùng class/schema của nhóm, không tạo domain model mới.

### Fixed event từ nguồn

`class` và `exam` không bị bỏ qua. TASK-017 hiện chỉ chuẩn hóa một thời điểm,
không cung cấp khoảng start/end hoặc các occurrence của lịch lặp. CLI không
đoán giờ kết thúc kể cả khi model trả chuỗi có hai giờ. Khi thiếu khoảng giờ,
CLI dừng trước Solver, trả `fixed_event_questions` với `needs_input` hoặc
`needs_confirmation` nếu ngày/nguồn cần xác minh.

Người dùng bổ sung `fixed_event_details` trong request hoặc file `--answers`
khi resume snapshot (định danh item_index tính từ 0, giữ source_id):

```json
{
  "fixed_event_details": [{
    "source_id": "syllabus-1", "item_index": 1, "id": "CLASS1",
    "start_utc_seconds": 1796864400, "end_utc_seconds": 1796868000,
    "explicit_confirmation": true, "evidence_verified": true
  }]
}
```

Đây là khoảng giờ tuyệt đối UTC do người dùng xác nhận sau đối chiếu nguồn,
không phải flag do LLM cấp. `evidence_verified` bắt buộc khi item có issue, ảnh,
ngày mơ hồ hoặc start khác nguồn. Không có end hợp lệ hoặc chưa xác nhận thì
không gọi Solver/Checker. `DeadlineConfirmation` cũ vẫn chỉ dùng cho Submission;
CLI dùng adapter khoảng giờ riêng, không giả class thành deadline.

Event được ghép vào bản sao current_schedule; event cũ giữ nguyên. Cùng title
và khoảng giờ chỉ giữ một bản, ID cũ được ưu tiên; cùng ID khác dữ liệu bị từ
chối. `schedule_input` trong output cho phép đối chiếu chính dữ liệu đưa cho
hai tool. Solver preview và Checker cùng dùng lịch đã ghép; `committed=false`.
Không tự sinh những buổi học lặp chưa được người dùng cung cấp/xác nhận.

Output needs_confirmation chứa `confirmations`: source_id, item_index, revision,
questions và required_fields. Lấy đúng ba định danh của phiên để trả lời:

```json
{
  "answers": [{
    "source_id": "syllabus-1", "item_index": 0, "revision": 0,
    "explicit_confirmation": true,
    "when": {"year": 2026}
  }]
}
```

Với ngày/giờ còn thiếu hoặc sai, bổ sung year/month/day/hour/minute và offset UTC
tường minh. Với ảnh, chỉ đặt `evidence_verified: true` sau khi người dùng đã đối
chiếu ảnh với dữ liệu trích xuất. Conflicting source cần `resolve_conflicts` theo
quy tắc DeadlineConfirmation. Không lấy các cờ xác nhận này từ output model.

File answers cũng có thể bổ sung task_details hoặc sửa context lập lịch tường
minh. Nó không thay source/raw extraction. Snapshot cũ không được dùng làm output
mới. Mỗi lần resume replay đúng lịch sử xác nhận; chỉ tạo Repo sau khi tất cả
Submission hợp lệ. Repo nằm trong RAM, JSON giữ dữ liệu để đối chiếu; không ghi DB.

Mặc định operation=preview gọi solver rồi checker qua AgentLoop. operation=check
nhận thêm proposed_schedule để checker kiểm lịch người dùng cung cấp, không gọi
solver. Schedule dùng fixed_events/study_sessions và start_utc_seconds/end_utc_seconds
như JSON preview của Huy. Thiếu dữ liệu không được coi là thời gian rảnh có sẵn.

`success` nói workflow đã chạy xong; `schedule_valid` nói checker có chấp nhận lịch
không. Infeasible/conflict có thể là workflow completed với schedule_valid=false.
`answer` và `reasons` lấy từ tool thật; model_answer chỉ giữ để đối chiếu. Tất cả
kết quả là preview, committed=false; R05 không tự lưu lịch thật.

## Kiểm thử

```text
python tests/r05/cli_test.py PATH_TO_AI_AGENT build/r05-implementation/cli-results.json
python tests/r05/live_demo.py PATH_TO_AI_AGENT http://127.0.0.1:11434 qwen3-vl:4b-instruct PATH_TO_NEW_LIVE_OUTPUT
```

cli_test dùng HTTP mock và extractor/confirmation/Repo/solver/checker C++ thật.
Nó không chứng minh model hiểu ảnh. live_demo cần Ollama thật; dùng ảnh đề cương
fixture và expected.json độc lập, kiểm các field ảnh trước khi gửi xác nhận fixture
tường minh. Expected không được đưa vào prompt; UI thực tế cần người dùng xác nhận.
Script không ghi đè một thư mục run đã có.
