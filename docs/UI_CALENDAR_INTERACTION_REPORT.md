# EduSchedule — Báo cáo UI/UX & Calendar Interaction

Ngày: 31/12/2026 · Nhánh: `feat/ui-refresh` · Baseline: `6e09dcc`

Trạng thái: **Đã triển khai, đã kiểm thử tự động; chờ người dùng nghiệm thu trực tiếp**. Server đã khởi động và health PASS trong cùng phiên kiểm thử, nhưng kết nối từ trình duyệt nghiệm thu độc lập đến cổng 18766 bị timeout. Chưa xác nhận server có thể truy cập trực tiếp ngoài phiên chạy. Không commit, push hoặc merge. Không sử dụng Kaggle trong các kiểm thử này.

## 1. Phạm vi và kết quả

| Yêu cầu | Kết quả |
|---|---|
| Tổng quan: Việc hôm nay | StudySession, lịch cố định và deadline trong ngày; checkbox cho session và task; tiến độ theo phút. |
| Tổng quan: Đã bỏ lỡ | Nhận diện tại thời điểm kết thúc; tên, thời gian, thời lượng; đề xuất phục hồi theo từng session; preview và xác nhận; cảnh báo task quá hạn riêng. |
| Tổng quan: Hạn chót sắp tới | Chỉ task chưa hoàn thành có deadline từ ngày mai trở đi, sắp xếp theo thời hạn, có mức độ khẩn cấp; không đưa session tương lai vào. |
| Tiến độ | Hoàn thành/hoàn tác StudySession cập nhật SQLite, không trừ lặp; TaskStatus độc lập; kiểm tra dependency khi hoàn thành hoặc mở lại task. |
| Calendar tạo mới | Ba loại FixedEvent, StudySession và Deadline; click hoặc kéo chọn ô trống theo bước 15 phút; liên kết Task hiện hữu hoặc tạo mới cùng transaction. |
| Calendar move/resize | Kéo thân giữ nguyên thời lượng, kéo cạnh dưới điều chỉnh kết thúc; kiểm tra trạng thái Planned, khóa, thời gian, trùng lịch, deadline, dependency và giới hạn ngày; rollback/thông báo khi bị từ chối. |
| FixedEvent | Sửa/xóa có xác nhận, di chuyển/kéo giãn; không tự ý thay đổi lịch học đã tồn tại; từ chối xung đột và hướng dẫn xử lý; lặp mỗi ngày/mỗi tuần, chọn sửa/xóa một buổi hoặc cả chuỗi. |
| Deadline | Marker đỏ dạng mốc thời gian (giữ BUG-01); popup xem/sửa thông tin task, đánh dấu hoàn thành, phút đã học/còn lại; hỗ trợ deadline-only không tự lập lịch. |
| UI/UX | Giữ bảng màu, typography, sidebar và phong cách coastal của bản Hồng Anh; điều chỉnh bố cục Tổng quan, mở rộng Calendar, gom bộ lọc/cấu hình/xuất ICS, biểu tượng/trạng thái và popup nhất quán. |
| Lưu và đồng bộ | C++ backend + SQLite thật, kiểm chứng qua F5, khởi tạo lại runtime và restart HTTP server độc lập. |
| W01, W02, BUG-04 | Regression tự động PASS; không đánh dấu người dùng nghiệm thu. |

### Các giới hạn/quyết định cần người dùng xác nhận khi nghiệm thu

- Lịch lặp cần ngày kết thúc, tối đa 730 ngày, không có chuỗi vô hạn. Chỉnh sửa cả chuỗi dịch các occurrence hiện có theo độ lệch thời gian và sửa nội dung; không tự đổi quy luật/tăng giảm số lần lặp của chuỗi đã tạo.
- Form tạo/chỉnh sửa và tương tác Calendar mới dùng khoảng giờ trong cùng một ngày. Không có nghiệm thu mới cho thao tác kéo lịch xuyên nửa đêm.
- Khi bỏ tích session đã qua giờ kết thúc, session trở về Missed thay vì Planned; session tương lai trở về Planned. Điều này bảo toàn quy tắc tự động nhận diện thời gian; đã cập nhật test BUG-04 đúng yêu cầu mới.
- Nếu session hôm nay đã bỏ lỡ, có thể xuất hiện trong Việc hôm nay và Đã bỏ lỡ, mỗi vùng phục vụ thao tác khác nhau. Deadline hôm nay không lặp trong Hạn chót sắp tới.
- Adaptive Recovery tiếp tục dùng số phút còn lại của task và solver hiện hữu, không sửa deadline. Khi đã có lịch học bù đang hoạt động/đã hoàn thành thì không đề xuất trùng; trường hợp chưa phục hồi đủ cần người dùng xem kết quả và điều chỉnh lịch hiện có. Không tự xóa lịch gốc.
- FixedEvent xung đột với StudySession lưu sẵn bị từ chối: người dùng có thể dời/chọn khoảng khác, không tự chấp thuận việc ghi đè hay dời các session. 
- Việc hoàn thành Task là xác nhận đã xong nhiệm vụ, không tự suy ra từ phút học. Task chỉ có deadline dùng cờ deadline_only; Task chưa biết thời lượng vẫn giữ cách xử lý có sẵn.
- Chưa có kiểm thử trực tiếp bằng tay bởi **người dùng**; chưa xác nhận tương thích tất cả độ phân giải/trình duyệt/thiết bị. Browser regression kiểm 1280px và 768px ngoài kích cỡ mặc định, không dùng Kaggle thật.

## 2. Kiến trúc/backend đã thay đổi (phạm vi đã được xác nhận)

- `Task`: thêm thuộc tính `deadlineOnly` (mặc định false), để phân biệt mốc nộp bài với task chưa được ước lượng.
- SQLite migration tại chỗ: thêm `deadline_only`, bảng `session_progress_baseline` và bảng `fixed_event_recurrence`. Không reset dữ liệu người dùng. Bản sao DB trước migration: `ui/runtime_data/pre-ui-calendar-20261231-152648/` (primary.db và demo_scheduling.db).
- Khi chuyển trạng thái session: transaction đồng bộ trạng thái và tính lại số phút còn lại dựa trên mốc tiến độ + tổng thời lượng những session Completed; chặn dưới 0 và tránh trừ/hoàn tác lặp, kể cả khi vượt ước lượng. Trạng thái task độc lập với phút học.
- API `session_move` giữ hợp đồng cũ (không đổi thời lượng); thêm `session_resize`, `session_create` (có thể kèm Task mới) và `fixed_event_update`. Mở rộng API tạo/xóa fixed event để quản lý occurrence/series. Validator dùng lại để xác thực dữ liệu trước ghi.
- ConstraintValidator kiểm tra giới hạn học/ngày; Scheduler và Recovery cùng sử dụng giới hạn này, bỏ qua deadline-only khi phân bổ tự học. Không thay kiến trúc AI hay provider.
- get_state tự ghi Planned → Missed khi đã kết thúc, client kiểm tra theo chu kỳ 5 giây khi có session đến hạn hoặc chuyển ngày (khi không mở popup). Không đánh dấu session đang diễn ra/future thành Missed. 
- Recovery: preview không ghi lịch đề xuất; xác nhận mới commit, kiểm tra đề xuất trùng/cũ, lưu liên kết với session gốc, giữ lịch sử. Fixed recurrence triển khai bằng occurrence thực trong DB để Scheduler không cần domain lặp mới.
- HTTP server giữ kiến trúc thin adapter đến C++ và invalidate proposal sau mutation.

## 3. File thay đổi

| File | Vai trò |
|---|---|
| CMakeLists.txt | Đăng ký test mới trong CTest. |
| src/agent/api_cli.cpp | API mới; validate move/resize/create/update; status, dependency, expiry, recovery chống trùng, deadline-only. |
| src/models/Task.h, src/models/Task.cpp | Cờ deadline-only và điều kiện hợp lệ. |
| src/models/sqlite_task_repository.h, src/models/sqlite_task_repository.cpp | Migration SQLite, transaction cập nhật tiến độ, recurrence, atomic create, expiry. |
| src/scheduler/constraint_validator.h, src/scheduler/constraint_validator.cpp | Hard constraint quota theo ngày. |
| src/scheduler/scheduler.cpp | Phân bổ theo quota và deadline-only, recovery. |
| src/tools/ScheduleSolverTool.cpp | Loại deadline-only khỏi danh sách task chưa xếp lịch. |
| ui/server.py | API allowlist và quản lý proposal. |
| ui/static/app.js | Tổng quan, calendar interaction, form, trạng thái, API sync/rollback. |
| ui/static/index.html | Bố cục, vùng mở rộng và modal. |
| ui/static/styles.css | Trạng thái trực quan, handle kéo giãn, responsive, giữ hệ thiết kế. |
| tests/ui_calendar_interaction_test.py | Test logic/API mới qua AppRuntime, C++ và SQLite thật. |
| tests/t11_calendar_api_test.py | Regression W02/BUG-04 theo semantics mới. |
| tests/t11_calendar_browser_test.mjs | Regression browser thật qua CDP, pointer resize/chọn slot, recurrence, responsive và console errors. |
| docs/UI_CALENDAR_INTERACTION_REPORT.md | Báo cáo này. |
| docs/evidence/ui-calendar-interaction/ | Log và ảnh minh chứng local (ignored bởi Git, không commit). |

## 4. Kiểm thử thực tế

| Kiểm thử | Kết quả | Minh chứng |
|---|---|---|
| CMake configure/build Release | PASS | reconfigure.log, build.log |
| CTest toàn bộ | PASS 38/38, 0 FAIL, 28.49s | ctest.log |
| API tương tác mới | PASS 4 nhóm | api-ui.log |
| API W02 + BUG-04 | PASS 8 nhóm | api-w02.log |
| HTTP restart (DB tạm độc lập) | PASS: Task, Completed Session, chuỗi lịch cố định và phút còn lại qua restart; hoàn tác sau restart | http-restart.log |
| W01 image chat + vision extraction | PASS 2/2 | w01-chat.log, w01-vision.log |
| Browser regression | PASS 17 nhóm | browser-final.log |
| JS runtime/console errors | PASS: không exception/console.error trong lượt browser cuối | browser-final.log |
| Nghiệm thu người dùng trực tiếp | **PENDING** | Cần người dùng xác nhận. |

Phạm vi test mới: TaskId hợp lệ, tạo Task/session atomic khi bị từ chối, move cùng/khác ngày giữ thời lượng, resize tăng/giảm, overlap, quota, dependency, deadline, fixed edit/delete, idempotency và saturation/out-of-order undo, recurrence theo ngày/tuần và scope, deadline-only, expiry đúng thời điểm, preview/confirm recovery và chống trùng. W02 gồm giới hạn giờ study-window (đảo ngược/bằng nhau), dataset tách biệt, BUG-04 gồm 7 mốc thời gian và phục hồi 90 phút, bảo toàn lịch sử, DB primary không bị thay đổi.

Browser test bao gồm cả Overview, Calendar, tạo/sửa/xóa, drag/resize, F5, dataset, recovery preview/cancel, xác nhận recovery qua luồng Recovery hiện hữu, và màn hình 1280/768. Browser ban đầu không chạy được vì môi trường sandbox (Edge Page.navigate/Chrome crashpad); chạy lại Edge với tùy chọn **chỉ test** EDUSCHEDULE_TEST_HEADLESS_RESTRICTED=1 trong profile tạm, loopback, PASS 17 nhóm. Không thay đổi cấu hình trình duyệt của người dùng. Các log lần thử ban đầu được giữ lại để minh bạch.

### Chạy lại

Tại root repository:

```powershell
cmake --build build/release --config Release
ctest --test-dir build/release -C Release --output-on-failure
python -B tests/ui_calendar_interaction_test.py build/release/ai_agent.exe
python -B tests/t11_calendar_api_test.py build/release/ai_agent.exe
```

## 5. Ảnh minh chứng UI

Các file nằm trong `docs/evidence/ui-calendar-interaction/`, chụp từ browser thực, dùng database test riêng:

- ![Tổng quan mới](evidence/ui-calendar-interaction/overview-new.png)
- ![Calendar mới](evidence/ui-calendar-interaction/calendar-new.png)
- ![Popup tạo mới](evidence/ui-calendar-interaction/create-modal-new.png)
- ![Preview phục hồi](evidence/ui-calendar-interaction/recovery-modal-new.png)
- `overview-1280.png`, `overview-768.png`: responsive.
- `browser-deadline.png`, `browser-bug04-overview.png`, `browser-bug04-past.png`, `browser-bug04-future.png`, `browser-bug04-recovery-preview.png`: hồi quy.

## 6. Hướng dẫn khởi động và nghiệm thu

Địa chỉ dự kiến nghiệm thu: http://127.0.0.1:18766/ (offline, binary Release thật, SHA-256 rút gọn 3ef8cef77e585744). Server đã in thông báo khởi động, từng phản hồi health/state trong cùng phiên kiểm thử. Lần kiểm tra lại từ phiên shell riêng và trình duyệt in-app bị timeout; không đánh dấu truy cập trực tiếp PASS.

Nếu trình duyệt không kết nối được, chạy tại root trên máy người dùng (nếu cổng đang bị chiếm, đổi 18766 thành 18767 và mở URL tương ứng):

```powershell
$env:EDUSCHEDULE_UI_BACKEND='offline'
$env:EDUSCHEDULE_BACKEND='offline'
python -B ui/server.py --port 18766 --binary build/release/ai_agent.exe --data-dir ui/runtime_data
```

1. Mở server; chọn dataset demo ở sidebar nếu muốn dùng dữ liệu minh họa, hoặc tạo task/lịch bằng dataset primary. Không tự seed/reset primary; lúc khởi động primary trống.
2. Tổng quan: tích/bỏ tích buổi tự học và quan sát số phút còn lại, TaskStatus, Calendar; deadline hôm nay và sắp tới riêng biệt.
3. Calendar: Tạo mới → lịch cố định, buổi tự học, hạn chót; thử kéo chọn ô trống, kéo di chuyển, kéo giãn, thử trùng lịch và kiểm tra phản hồi.
4. Lịch cố định: tạo lặp hàng ngày/hàng tuần có ngày kết thúc; chỉnh sửa một buổi/cả chuỗi, xóa có xác nhận.
5. Dataset phục hồi: chọn mục bị bỏ lỡ, xem trước lịch bù, xác nhận, kiểm tra lịch sử session gốc và không tạo trùng.
6. F5 để xác nhận dữ liệu đã lưu. Kiểm tra màn hình laptop và thao tác resize trực tiếp.

**Kết luận:** Các lượt kiểm thử tự động cuối PASS theo phạm vi trên. Chưa tự đánh dấu nghiệm thu người dùng PASS. Không commit/push/merge.

