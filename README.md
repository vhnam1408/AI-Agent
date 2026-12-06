> Tài liệu bàn giao hiện tại: [R01-R05-R06](docs/R01-R05-R06.md).
> Kết quả hiện tại: R05 25/25, R06 31/31, partial 9/9; full root BLOCKED, live chưa chạy.
> Các hướng dẫn/mốc cũ bên dưới được giữ làm lịch sử; build mới dùng build/current theo tài liệu chính.

> Repository làm việc chính: `E:/AntiGravity/AI Agent/AI-Agent`, branch `feature/r06-latest-integration`.
> Xem hiện trạng và hướng dẫn bàn giao tại [R01/R05/R06](docs/R01-R05-R06.md). Minh chứng `docs/evidence/r01-r05-r06/` chỉ giữ local, không thuộc commit bàn giao.
> Notebook demo chính: `kaggle/EduSchedule-Agent.ipynb` (5 code cell). Phần bàn giao CORE-01A bên dưới được giữ theo thời điểm viết; log/build cũ nằm trong Archive, không phải kết quả chạy mới.

# EduSchedule-Agent

Agent hỗ trợ lập lịch học. Public header nằm trong `include/`; implementation
và các module nghiệp vụ nằm trong `src/`. Các header Agent/Client cùng tên trong
`src/` chuyển tiếp tới `include/`, cần giữ để tương thích code đang dùng.

## Clone, build và kiểm thử

```powershell
git clone https://github.com/vhnam1408/AI-Agent.git
cd AI-Agent
```

Các thay đổi trên checkout cần được nhóm review và đưa vào Git trước khi người
khác clone được đúng bản này. Không đưa thư mục build hoặc staging lên Git.

`build/` là thư mục build duy nhất cần dùng hằng ngày: chứa chương trình `.exe`,
thư viện biên dịch, cache CMake và kết quả test. Không sửa code trong thư mục này.
`build/archive/agent-foundation/` giữ bản build CORE-01A cũ;
`build/archive/structure-audit/` giữ bản build kiểm tra cấu trúc trước đây.
Hai bản lưu chỉ để tra cứu log/bằng chứng; cache của chúng còn đường dẫn cũ,
không chạy build/test trong archive. Mọi lần build/test mới đều dùng `build/`.

Yêu cầu: CMake >= 3.20, Ninja, compiler/thư viện hỗ trợ **C++23**
(`std::expected`, `std::format`, `std::print`), libcurl và Python 3.
SQLite3 được CMake phát hiện tùy chọn; các test SQLite chỉ đăng ký khi có thư viện.
Cấu hình hiện tại dùng C++23, dù mô tả đồ án ban đầu đề cập C++17.

Đã kiểm chứng trên PowerShell, MSYS2 UCRT64 tại `C:/msys64/ucrt64`, GCC 16.1.0.
Chạy mọi lệnh dưới từ **thư mục gốc repo**:

```powershell
$env:PATH = 'C:/msys64/ucrt64/bin;' + $env:PATH
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build -j 4
ctest --test-dir build -R '^(agent_contract|agent_foundation|task025_unit)$' -V --output-log build/core-01a-tests.log
ctest --test-dir build --output-on-failure --output-log build/full-suite.log
```

Ba nhóm CORE-01A chạy offline. `agent_contract` dùng `MockLLMClient`, `DummyTool`
và parser giả của `DemoAgent`; `agent_foundation` dùng parser thật và Repo trong RAM.
Các test HTTP dùng server giả trên localhost, không yêu cầu model/GPU/API key.
CTest đặt working directory riêng cho test cần fixture; không cần `cd` vào build.

Kết quả kiểm chứng ngày 27/11/2026 trên checkout hiện tại: build mới thành công,
3/3 nhóm CORE-01A đạt, toàn bộ 16/16 root CTest đạt, `ai_agent.exe --help` exit 0.
Ca thành công có 2 callback/1 lần tool thực thi; ca deny với budget 1 có
1 callback/0 lần tool thực thi. Log nằm trong thư mục build mới ở các lệnh trên.

Liệt kê test thực tế: `ctest --test-dir build -N`.
Root CMake đăng ký Agent, scheduler, schedule solver/conflict checker, trajectory/ICS,
memory/SQLite (khi có SQLite), web search, Ollama mock và TASK-013.
TASK-017/021 có CMake riêng tại `tests/deadline_extractor/`, không nằm trong root suite.
Một số file test khác chưa được root CMake đăng ký; không tính chúng là đã chạy.

## Chạy ứng dụng

Kiểm tra CLI không cần model:

```powershell
.\build\ai_agent.exe --help
```

Ví dụ chạy thật, cần Ollama đang phục vụ và tên model đã cài:

```powershell
.\build\ai_agent.exe --agent --model TEN_MODEL --goal "Tinh 15 + 17 bang calculator" --max-steps 6 --output output/agent_result.json
```

Ví dụ Ollama thật trên chưa được chạy trong lượt rà soát cấu trúc. Đầu ra nằm
trong `output/`. Các đường dẫn CLI tương đối được tính từ working directory.

## Skill Markdown

`skills/` là đường dẫn duy nhất để lưu skill của dự án:

```text
skills/adaptive_recovery.md
skills/deadline_extraction.md
skills/task_decomposition.md
```

Ba file trên hiện là placeholder **0 byte**, được chuyển nguyên trạng từ thư mục
cũ. Nhóm Tool/Skill cần bổ sung nội dung. Không coi file rỗng là skill đã dùng được.

API tại `src/agent/SkillLoader.h` nhận đường dẫn tường minh. Cách dùng dự kiến,
chạy từ gốc repo sau khi nhóm hoàn thiện implementation:

```cpp
edu_schedule::SkillLoader loader("skills");
auto skill = loader.load("deadline_extraction.md");
```

Yêu cầu mẫu: "Trích xuất hạn nộp bài tập"; file dự kiến nạp là
`deadline_extraction.md`. **Chưa nạp được qua SkillLoader thật**:
`src/agent/SkillLoader.cpp` rỗng, chưa có định nghĩa constructor/load/loadAll,
chưa có target hoặc test SkillLoader trong CMake, CLI chưa gọi loader.
Chỉ đổi thư mục không khắc phục được phần triển khai còn thiếu. Khi chạy từ vị
trí khác, caller phải truyền đường dẫn tới thư mục `skills` của repo; không có
cơ chế tự tìm theo vị trí executable. Không suy diễn rằng Agent đã chọn skill.

Đã thử biên dịch/liên kết probe gọi API trên từ gốc repo với `g++ -std=c++23`,
`-I src` và `src/agent/SkillLoader.cpp`: linker exit 1, báo `undefined reference`
tới constructor và `SkillLoader::load`. Lệnh
`cmake --build build --target skill_loader_test` báo
`unknown target 'skill_loader_test'`. Chưa có kết quả nạp skill thành công để bàn giao.

## Thư mục và dữ liệu

| Đường dẫn | Vai trò / trạng thái |
|---|---|
| `include/`, `src/` | Agent, Client, Tool, Harness, Scheduler và domain model; giữ cấu trúc hiện có. |
| `skills/` | Skill Markdown; hiện chỉ có placeholder, thiếu loader runtime. |
| `tests/` | Unit/integration test; fixture tại `tests/fixtures/`, một phần fixture tại `assets/`. |
| `benchmark/` | Hiện chỉ có `.gitkeep`; chưa có bộ task benchmark hoặc điểm chạy evaluation. |
| `assets/` | Đầu vào text/ảnh, mock web search và fixture TASK-013 được Git theo dõi. |
| `config/` | Schema deadline response có nội dung; ba JSON ở gốc hiện rỗng, chưa dùng làm cấu hình chạy được. |
| `docs/` | Hợp đồng Agent, kiến trúc/sơ đồ, TASK-013/017/021/025, ghi chú persistence và bàn giao CORE-01A. |
| `kaggle/` | Notebook/metadata chỉ có trên checkout, chưa tracked; không bắt buộc cho build/test offline. |
| `.kagglex/staging/` | Gói upload sinh trên máy, được ignore theo đúng đường dẫn. |
| `build/` | Build chính: executable, cache CMake và log test mới; không đưa lên Git. |
| `task24_schedule.ics` | Output do test ICS sinh ở gốc repo; không phải fixture, ignore riêng file này. |

Không ignore toàn bộ `.ics` hoặc `.log`: fixture ICS tương lai và log bàn giao
trong `docs/` vẫn có thể được chia sẻ. `kaggle/kernel-metadata.json` tham chiếu
notebook chưa có cùng tên trong thư mục; cần Nam xác nhận trước khi chia sẻ,
không tự đổi tên notebook hoặc publish cấu hình tài khoản.

## Việc cần nhóm hoàn thiện

- Cung cấp đề OOP mục VI và PROJECT PLAN mục 9 để đối chiếu chính xác cây thư mục
  và người phụ trách. Hai tài liệu chưa có trong checkout khi rà soát;
  chưa khẳng định cấu trúc này đã đáp ứng đầy đủ hai tài liệu.
- Nhóm Tool/Skill: triển khai `SkillLoader` theo contract hiện có (kiểm tra đường
  dẫn/symlink), viết nội dung skill, đăng ký target/test và ghép CLI/Agent.
- Nhóm Harness/Evaluator: bổ sung bộ task trong `benchmark/` và điểm chạy evaluation.
  Harness/Evaluator hiện có mã, nhưng điều đó chưa chứng minh benchmark end-to-end.
- Nhóm xác nhận người phụ trách ba config JSON rỗng và các test chưa đăng ký.
  Không tạo thêm placeholder hoặc tính năng để làm đầy cây thư mục.
- Nam: xác nhận bộ notebook/metadata Kaggle sẽ chia sẻ. Bàn giao Agent cho Ân xem
  `docs/AGENT_FOUNDATION_HANDOFF.md`; bằng chứng mới ở
  `build/core-01a-tests.log`. Log cũ
  `build/archive/agent-foundation/core-01a-verification.log` được giữ nguyên.
