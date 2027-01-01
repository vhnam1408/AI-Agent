# EduSchedule — BUG-02 / BUG-03 / Calendar Constraint Feedback

- Ngày: 31/12/2026 (UTC+7).
- Repository hiện tại: AI-Agent-UI-Review; nhánh feat/ui-refresh; HEAD 6e09dcc, giữ nguyên working tree UI đã triển khai trước đó.
- Không commit, push, merge; không sửa BUG-01 (thanh tiến độ).

## 1. Nguyên nhân gốc và cách sửa

**BUG-02:** API kiểm tra toàn bộ lịch đã lưu sau một thao tác kéo thả. Trong bản sao DB demo thực tế, ngày đang kéo có 180/180 phút, nhưng ngày khác đã có 240/180 phút (thiết lập hạn mức thấp hơn lịch đã lưu). Di chuyển OOP từ 17:00–18:00 sang 18:00–19:00 giữ nguyên thời lượng vẫn bị từ chối bởi lỗi hạn mức không liên quan. Không phải do buổi đang kéo bị tính hai lần. Đã tái hiện trước và replay sau bản sửa trên bản sao, không chỉnh DB demo gốc.

API xây dựng lịch ứng viên bằng cách thay thế session cũ (không cộng thêm), chạy ConstraintValidator trên ứng viên và trên lịch gốc; từ chối toàn bộ vi phạm mới, xấu đi, vi phạm của session đang chỉnh hoặc dependency bị ảnh hưởng. Hạn mức ngày, trùng lịch, deadline, dependency và lock vẫn được thực thi. Vi phạm cũ không liên quan không chặn thao tác hợp lệ, không bị tự động xóa hoặc coi là hợp lệ toàn bộ.

**BUG-03:** đề xuất có thể không được dùng khi một phần nhiệm vụ không còn đủ chỗ hoặc lịch gốc đã có xung đột. Scheduler nay tận dụng phần thời gian liên tục còn rảnh kể cả phần lẻ phút, ưu tiên hạn nộp gần nhất trong tập task sẵn sàng, vẫn xét dependency và hết sức tránh làm xấu tình trạng lịch hiện có. Nếu không đủ chỗ, trả PartiallyScheduled và phần còn thiếu theo nhiệm vụ; vẫn lưu được các session mới hợp lệ sau xác nhận. Giữ nguyên session cũ, không xoá/di chuyển tự động. Validator append-only kiểm tra các vi phạm mới hoặc bị làm nặng hơn; thay đổi cấu hình cửa sổ học vẫn yêu cầu kiểm tra đầy đủ. Không khẳng định thuật toán tham lam tối ưu toàn cục.

**Deadline:** thao tác deadline_move cập nhật trường deadline của Task, không tạo StudySession hoặc chạy Scheduler. Deadline mới sớm hơn kết thúc một buổi học liên quan đã lưu (Planned hoặc Completed) bị từ chối kèm tên và ngày giờ; chỉnh qua popup Task cũng kiểm tra tương tự. Week/day: kéo marker theo ngày/giờ, bước 15 phút; nếu kéo ngang một marker được ghim ở biên, giữ giờ gốc. Month: đổi ngày, giữ giờ cũ; ngoài khoảng 06:00–22:00 có thể sửa giờ bằng popup. Không hỗ trợ resize; marker đỏ được giữ nguyên.

**UX:** phản hồi lỗi có user_message tiếng Việt dựa trên dữ liệu thật; trường hợp nhiều vi phạm ưu tiên một nguyên nhân dễ xử lý (ví dụ trùng lịch trực tiếp trước quota), API vẫn trả các vi phạm chi tiết. Toast lỗi đọc được lâu hơn và trạng thái của thao tác mới thay thế toast kết quả trước, không dùng màu đơn thuần. Lỗi API/kết nối/runtime được phân biệt với lỗi nghiệp vụ, không tự retry mutation. Khi thất bại, UI giữ nguyên lịch đã lưu.

**Nhiệm vụ:** nút Tạo lịch đề xuất cho task, xem trước chỉ các session mới của task với số phút xếp được/còn thiếu; xác nhận hoặc hủy tại tab Nhiệm vụ. Các task khác và dependency vẫn tham gia kiểm tra nhưng không tự thêm buổi cho task khác. Nếu prerequisite chưa được đáp ứng, đề xuất hướng xử lý; không sinh trùng lịch hoặc cấp quá thời lượng còn thiếu. Preview chỉ đọc; cần xác nhận để ghi.

## 2. File thay đổi trong lượt này

| File | Vai trò |
| --- | --- |
| src/agent/api_cli.cpp | Manual validation, lỗi nghiệp vụ có dữ liệu thật, deadline_move, kiểm tra deadline khi sửa Task, preview/commit scope |
| src/scheduler/constraint_validator.h, .cpp | API bổ sung validateAppendOnly; giữ kiểm tra strict hiện tại |
| src/scheduler/scheduler.h, .cpp | Thêm onlyTask tùy chọn; ưu tiên deadline, tận dụng khe rảnh, giữ partial và kiểm tra dependency |
| src/tools/ScheduleSolverTool.cpp | Truyền tùy chọn task_id và trả báo cáo còn thiếu |
| src/tools/ConflictCheckerTool.cpp | Tái sử dụng validator append-only cho đề xuất, báo xung đột cũ |
| ui/server.py | Routing deadline, pending proposal và xử lý lỗi thực sự |
| ui/static/app.js | Drag deadline, toast, đề xuất riêng, partial summary |
| ui/static/styles.css | Con trỏ kéo phù hợp, giữ nguyên marker và visual style |
| CMakeLists.txt | Đăng ký test nghiệp vụ mới |
| tests/calendar_constraint_feedback_test.py | Regression API/SQLite, kiểm tra SHA-256 dữ liệu khi từ chối |
| tests/t11_calendar_browser_test.mjs | Regression Chromium giao diện thật, backend và SQLite thật |
| docs/CALENDAR_CONSTRAINT_FEEDBACK_REPORT.md | Báo cáo này |

Các file Task/TaskRepository, index.html, và test UI từ lượt trước vẫn đang có thay đổi chưa commit; không refactor lại. Hai header Scheduler/Validator được mở rộng tương thích sau thông báo phạm vi. Không thêm migration/schema hoặc sửa domain model trong lượt fix này.

## 3. Kiểm thử thực tế

| Nhóm | Kết quả | Minh chứng (thư mục evidence/calendar-constraint-feedback/) |
| --- | --- | --- |
| Build C++ release | PASS | build-scheduler.log, build-last.log |
| CTest toàn bộ | PASS 39/39, 0 fail, 14,27 s | ctest-final.log |
| API regression mới (SQLite thật) | PASS 22 nhóm | api-feedback-final.log |
| Replay BUG-02 trên bản sao dữ liệu demo | PASS; hash DB gốc không đổi | replay-demo-copy.log |
| HTTP restart mới | PASS; move, deadline, proposal, từ chối không đổi hash, không trùng | http-restart.log |
| Browser regression Chrome | PASS 23 nhóm, exit 0, không runtime exception/console.error | browser-last.log |
| W01 image/chat + vision | PASS 2/2 (offline mock AI) | w01-chat.log, w01-vision.log |
| W02, BUG-04 và Adaptive Recovery | PASS regression CTest/browser, lịch sử còn nguyên | ctest-final.log, browser-last.log |
| Nghiệm thu trực tiếp người dùng | PENDING | Chờ người dùng xác nhận |

Các lượt Edge trước bị CDP Page.navigate timeout hoặc assertion chờ UI sau F5; đã sửa điều kiện chờ test và chạy lại Chrome thành công. Live Kaggle không kiểm thử do ngoài phạm vi. Không chủ động gây hỏng SQLite, mạng hoặc runtime để kiểm thử kỹ thuật; đã kiểm tra đường đi mã xử lý lỗi và regression JS.

### Ma trận nghiệp vụ và UX

Các test từ chối API khẳng định SQLite không đổi bằng SHA-256. Browser kiểm tra vị trí/giá trị không đổi, thông báo và dữ liệu thật. Kết quả UX dưới đây là đánh giá tự động/nội dung, không phải đánh giá usability từ người dùng.

| Trường hợp | Kết quả kỹ thuật | UX — nguyên nhân, dữ liệu, cách sửa |
| --- | --- | --- |
| Cùng ngày đúng quota / khác ngày / liền kề | PASS | Kéo được, giữ nguyên duration; không đếm vị trí cũ |
| Trùng FixedEvent | PASS từ chối | Tên lịch cố định và hai khoảng giờ, chọn giờ khác |
| Trùng StudySession | PASS từ chối | Tên buổi học và hai khoảng giờ, chọn giờ khác |
| Vượt hạn mức ngày / đúng hạn mức | PASS | Ví dụ 195/180 phút, vượt 15; đổi ngày hoặc giảm thời lượng |
| Dependency | PASS từ chối | Tên task phụ thuộc và tiên quyết, dời theo thứ tự |
| Vượt deadline / deadline mới quá sớm | PASS từ chối | Hạn mới, tên task, giờ kết thúc buổi; dời hạn hoặc chỉnh lịch |
| Ngoài cửa sổ học | PASS từ chối | Giờ chọn và 08:00–22:00; chọn giờ trong khung |
| Buổi khóa | PASS từ chối | Mở khóa trước khi di chuyển hoặc kéo giãn |
| Resize tăng/giảm và resize xung đột | PASS | Quota/overlap nêu rõ, trả về vị trí cũ |
| FixedEvent tạo và sửa xung đột | PASS | Tên cả hai lịch, giờ và phương án sửa |
| Deadline ngày, tuần, tháng; milestone | PASS | Marker đỏ, không resize, tự đồng bộ, lưu SQLite |
| Partial 45 + 15 phút | PASS | Phần hợp lệ có thể xác nhận, nêu phần còn thiếu |
| Đề xuất riêng / xác nhận / hủy / chống trùng | PASS | Xem trước và xác nhận ở Nhiệm vụ; không đụng task khác |
| F5, đổi dataset, restart, What-if, Recovery | PASS | Dữ liệu/thiết lập còn nguyên; lịch sử missed không mất |
| Màn hình 1280px và 768px | PASS | Kiểm tra bố cục trên Chromium thực |

## 4. Ảnh minh chứng

Ảnh chụp từ trang thật, test data riêng; không phải mockup.

![Trùng lịch cố định](evidence/calendar-constraint-feedback/feedback-fixed-overlap.png)
![Trùng buổi tự học](evidence/calendar-constraint-feedback/feedback-study-overlap.png)
![Vượt hạn mức](evidence/calendar-constraint-feedback/feedback-quota.png)
![Dependency](evidence/calendar-constraint-feedback/feedback-dependency.png)
![Ngoài giờ học](evidence/calendar-constraint-feedback/feedback-window.png)
![Buổi học khóa](evidence/calendar-constraint-feedback/feedback-locked.png)
![Vượt deadline](evidence/calendar-constraint-feedback/feedback-after-deadline.png)
![Deadline mới xung đột](evidence/calendar-constraint-feedback/feedback-deadline-conflict.png)
![Đề xuất riêng tại Nhiệm vụ](evidence/calendar-constraint-feedback/task-proposal-preview.png)
![PartiallyScheduled](evidence/calendar-constraint-feedback/global-partial-preview.png)

## 5. Server và nghiệm thu

Server mới được khởi động từ build/release/ai_agent.exe, cổng 18766, offline. Trong phiên chạy server: GET /api/health ok=true, SHA256 short e03d7a2dd23f7747; GET /api/state ok=True. Dùng DB runtime hiện tại, mặc định dataset primary; chọn dataset Demo nếu muốn kiểm tra dữ liệu có sẵn. Tab in-app vẫn bị ERR_CONNECTION_TIMED_OUT trong môi trường kiểm thử; chưa xác nhận truy cập được bằng tab người dùng. Nếu không vào được bằng trình duyệt thường, khởi động từ PowerShell của máy thật, tại repo:
   
```powershell
$env:Path="C:\msys64\ucrt64\bin;$env:Path"
python -B ui/server.py --port 18766 --binary build/release/ai_agent.exe --data-dir ui/runtime_data --pid-file ui/runtime_data/calendar-feedback-server.pid.json
```

Nếu cổng báo bận, chọn cổng khác chưa dùng (ví dụ 18801) thay cả URL tương ứng. Không dừng tiến trình khác tùy tiện.

Nghiệm thu: mở http://127.0.0.1:18766/; chọn Demo nếu cần; kéo một session hợp lệ, kéo trùng lịch, resize vượt quota, kéo marker deadline trước/sau giờ kết thúc session. Tại Nhiệm vụ chọn Tạo lịch đề xuất, xem phút thiếu, hủy rồi thử lại, xác nhận và F5. Kiểm tra không trùng dữ liệu. Nghiệm thu trực tiếp vẫn PENDING.

## 6. Tinh chỉnh UX thông báo cuối (31/12/2026)

Người dùng đã xác nhận PASS trực tiếp những chức năng triển khai trước, bao gồm kéo thả deadline. Lượt này chỉ thay đổi phạm vi và trình bày thông báo; không đổi Scheduler, ConstraintValidator, domain, SQLite hay hợp đồng xác nhận/lưu lịch.

- Nguyên nhân: schedule_preview task_id trước đây lấy toàn bộ cảnh báo strict của lịch lưu, kể cả ngày khác không liên quan. Popup dùng kiểu đỏ của mục quá hạn và có thể lặp cùng một cảnh báo quota cho từng session.
- API (api_cli.cpp): lọc thông báo preview theo session mới, ngày địa phương bị tác động và dependency tương ứng; lỗi cấu trúc thực sự chặn kiểm tra vẫn báo. Lệnh kiểm tra/đề xuất toàn lịch vẫn nhận đầy đủ cảnh báo nhưng nội dung trùng nhau chỉ xuất hiện một lần. Kết quả kiểm tra, validation.valid và validation.violations không đổi.
- Frontend (app.js/styles.css): cảnh báo không chặn dùng nền vàng, từ chối do ràng buộc dùng đỏ. Popup đề xuất riêng không hiển thị cảnh báo quota cũ ở ngày khác; thiếu phút vẫn hiển thị. Loại bỏ toast kết quả cũ và toast thành công dư thừa khi đã có banner xác nhận.
- Test: bổ sung ca tạo khác ngày không báo lỗi cũ; partial scope không báo quota ngày khác; toàn lịch vẫn báo một lần; dependency chặn xác nhận màu đỏ; tạo hợp lệ chỉ một toast thành công; so màu CSS trên browser thật. Không thay đổi nghiệp vụ.

| Regression | Kết quả |
| --- | --- |
| C++ release | PASS |
| CTest | PASS 39/39, 0 failed, 16,79 giây |
| API SQLite | PASS 25 nhóm |
| Browser Chrome thực | PASS 23 nhóm, exit 0, không JS runtime exception/console.error |
| Giữ vị trí/dữ liệu khi vi phạm, deadline, BUG-04 và Adaptive Recovery | PASS regression |
| UX tinh chỉnh lần cuối — nghiệm thu trực tiếp | PENDING |

Lượt CTest đầu gặp lỗi code page Windows khi in tiếng Việt; đã sửa stdout của test thành UTF-8. Lượt browser đầu đọc banner trước khi render xong; đã chỉnh test chờ banner đúng dữ liệu, chạy lại thành công.

Log và ảnh ở evidence/calendar-feedback-polish/. Các ảnh chính:
- task-proposal-preview.png — đề xuất riêng không có cảnh báo quota ngày khác.
- global-partial-preview.png — cảnh báo toàn lịch màu vàng, đúng một dòng.
- scoped-dependency-blocked.png — dependency chặn xác nhận màu đỏ.
- manual-create-unrelated-day.png — tạo StudySession hợp lệ, chỉ báo thành công.

Không commit, push hoặc merge.

## 7. Final UX Fix — Hoàn thiện cảnh báo & Đồng bộ hoàn thành Task/StudySession (31/12/2026)

### Phạm vi & nguyên tắc
- Nhánh: `feat/ui-refresh`, baseline `6e09dcc`, không tạo nhánh mới, không commit/push/merge.
- Giữ nguyên thiết kế UI của Hồng Anh và không sửa BUG-01 (thanh tiến độ).
- Không đổi database schema (tái sử dụng `app_settings` và `session_progress_baseline`), không đổi header domain model (`Task.h`, `StudySession.h`, `Schedule.h`) hay `scheduler.h`/`constraint_validator.h`. Chỉ bổ sung 2 phương thức khai báo tương thích ngược trong `src/models/sqlite_task_repository.h`.

### Vấn đề 1 — Tinh chỉnh cảnh báo UX (rà soát bản GPT trước + bổ sung)
- Phần GPT đã làm (không lặp lại): `validateManualChange`, `previewNotices` lọc cảnh báo `schedule_preview` theo `task_id`, phân biệt màu vàng (cảnh báo không chặn) và đỏ (chặn thao tác), loại bỏ toast trùng khi đã có banner xác nhận.
- Bổ sung hoàn thiện:
  - `src/scheduler/scheduler.cpp` (`createRecoveryProposal`): chuyển bước kiểm tra cuối từ `validateSchedule` sang `validateAppendOnly` (đồng bộ với `createProposal` và `ConflictCheckerTool`) để vi phạm cũ không liên quan (ví dụ ngày quá quota khác) không chặn đề xuất phục hồi hợp lệ.
  - `src/agent/api_cli.cpp` (`recovery_preview`): bổ sung `retained_conflicts` và `blocking_feedback` theo phạm vi phiên học bù mới (thay vì strict toàn lịch), giữ nguyên `validation.valid`.
  - `src/agent/api_cli.cpp` (`calendarFailure`): loại bỏ phần tử trùng `user_message` trong mảng `violations` theo đúng thứ tự ưu tiên.
  - `ui/static/app.js` (`previewRecovery`, `renderRecoveryTab`): hiển thị `blocking_feedback` màu đỏ (`error`) và `retained_conflicts` màu vàng (`warning`); khi không có đề xuất mà không có blocker cứng thì dùng toast vàng.

### Vấn đề 2 — Đồng bộ hoàn thành Task và StudySession
- `src/models/sqlite_task_repository.h/.cpp`: bổ sung `previewTaskCompletionSync` và `updateTaskWithSessionSync` chạy trong 1 `WriteTransaction`:
  - Theo dõi các session được hoàn thành tự động qua key `task_auto_completed:<taskId>` trong bảng `app_settings` (không đổi schema).
  - Đánh dấu Task `Done`: giữ nguyên baseline tiến độ trước khi đổi, tự chuyển các `StudySession` liên kết có trạng thái `Planned` (kể cả đã khóa, giữ nguyên `is_locked`) hoặc `Missed` chưa có lịch học bù active/completed sang `Completed` (màu xanh lá), đặt `remainingMinutes = 0`. Bảo toàn `Completed` thủ công, `Cancelled` và `Missed` đã có lịch học bù.
  - Bỏ tick Task (`Done` → `Todo`/trạng thái khác): chỉ khôi phục các session có trong danh sách tự động hoàn thành (nếu `previousStatus == Missed` hoặc `end <= now` thì trả về `Missed`, còn lại trả về `Planned`), giữ nguyên lịch sử hoàn thành thủ công, tính lại `remainingMinutes = clamp(baseline - sumCompleted, 0, estimatedMinutes)` (trừ khi người dùng nhập tường minh `remainingMinutes` mới).
  - Đồng bộ dọn metadata khi sửa trạng thái session thủ công (`updateStudySessionStatus`), `remove`, `clear`, `clearSchedule`, `replaceDemoData`, và `saveConfirmedScheduleAtomic`.
- `src/agent/api_cli.cpp` (`task_update`): giữ nguyên kiểm tra cycle, `DEPENDENCY_INCOMPLETE`, `DEADLINE_CONFLICT`; khi `markingDone`/`reopening` dùng `previewTaskCompletionSync` để kiểm tra ràng buộc dependency/cấu trúc (không chặn giả do session đang diễn ra, khóa hoặc ngày cũ quá quota), lưu qua `updateTaskWithSessionSync` và trả về cả `task` lẫn `schedule`.
- `ui/static/app.js` (tab Nhiệm vụ): bỏ ghi đè cứng `remaining_minutes: nextStatus === 'Done' ? 0 : t.estimated_minutes` để cả 3 nơi (Deadline popup, Tổng quan, tab Nhiệm vụ) gọi cùng luồng đồng bộ từ backend.

### Kiểm thử thực tế (`docs/evidence/final-ux-fix/`)

| Nhóm kiểm thử | Kết quả | Minh chứng |
| --- | --- | --- |
| Build C++ Release (Ninja) | PASS (0 warning/error) | `build.log` |
| CTest toàn bộ | **PASS 39/39, 0 fail (55,20 s)** | `ctest.log` |
| API regression `ui_calendar_interaction_test.py` | PASS | `api-ui.log` |
| API regression `calendar_constraint_feedback_test.py` | **PASS 30/30** (gồm Issue 1 `recovery_preview`/dedup & Issue 2 sync/manual/locked/cancelled/recovery/elapsed/5 cycles/dependency) | `api-feedback.log` |
| API regression `t11_calendar_api_test.py` | PASS | `api-t11.log` |
| Browser regression Chrome thực (`t11_calendar_browser_test.mjs`) | **PASS 24/24**, exit 0, 0 runtime exception/console.error (gồm sync qua Deadline, Tổng quan, tab Nhiệm vụ + F5) | `browser.log` |
| HTTP restart persistence độc lập (cổng 18771, 3 lần boot) | PASS (giữ `Done`/`Completed` sau restart; bỏ tick khôi phục `Planned`/`Missed`, giữ `Completed` thủ công, `remaining_minutes = 60` sau restart) | `http-restart.log` |
| Nghiệm thu trực tiếp người dùng | **PENDING** | Chờ người dùng xác nhận |

Ảnh minh chứng mới trong `docs/evidence/final-ux-fix/`:
- `task-sync-completed.png` — đánh dấu Task hoàn thành từ Deadline popup, các StudySession liên kết chuyển `Completed` màu xanh lá.
- `task-sync-reopened.png` — bỏ tick Task từ Tổng quan, session hoàn thành thủ công giữ màu xanh lá, session tự hoàn thành khôi phục `Planned`.
- `global-partial-preview.png`, `task-proposal-preview.png`, `scoped-dependency-blocked.png`, `manual-create-unrelated-day.png`.

### Server nghiệm thu
- Khởi động lại server offline từ `build/release/ai_agent.exe` tại cổng `18766` (cùng thư mục `ui/runtime_data`). Chi tiết health/SHA-256 ghi nhận trong phản hồi bàn giao.


