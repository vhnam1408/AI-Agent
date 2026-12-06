# R06 — Build, test và bàn giao

Remediation sau audit: dùng báo cáo mới trong `build/remediation-r01-r05-r06/`
để nghiệm thu source hiện tại. Các số liệu 26 ca/version Kaggle ở phần lịch sử
bên dưới không phải live rerun của source đã sửa. Bộ hiện tại có thêm Config
biên, protocol skill mâu thuẫn và arguments nhiều key; root CMake đăng ký R05/
R06 nhưng vẫn BLOCKED bởi 5 source test chưa nhận từ Anh.

Pipeline partial hiện có: configure/build `tests/r06/regression`, sau đó chạy
`ctest --test-dir BUILD_DIR --output-on-failure --no-tests=error`. Pipeline này
gồm R05 CLI, R06 deterministic, CLI skill paths và các nhóm regression có source.
Không thay thế full root suite. Python chạy `-O`/`PYTHONOPTIMIZE` bị từ chối rõ.
`reproduce.py --live` trả exit 2 nếu live BLOCKED; subprocess có timeout và log
exit code. Có thể dùng `--prefix-path C:/msys64/ucrt64` khi cần discovery CURL.

Hai CLI bật JSON chặt, caller AgentLoop cũ vẫn mặc định plain-text final để
tương thích TASK-025. Scripted skill test xác minh cổng parser/policy, không
chứng minh model chống prompt injection. Canonical containment của R08 còn
chờ Anh xử lý; không sửa loader hoặc production skills trong remediation.

Đọc [tài liệu bàn giao R01/R05/R06](../../docs/R01-R05-R06.md) trước khi xem source. Minh chứng `docs/evidence/r01-r05-r06/` chỉ giữ local, không thuộc commit bàn giao.
Repository chính duy nhất: `E:/AntiGravity/AI Agent/AI-Agent`.
Baseline mới: `3888334` (PR #25 của Anh/R08 đã merge). Branch làm việc:
`feature/r06-latest-integration`. Không tạo clone/worktree khác.

## 1. Source và đóng góp

- Anh: SkillLoader thật, selectSkills, setSkillLoader và injection trong onStart.
- Nam: nối loader vào CLI, đường dẫn skills, --skills-dir, giữ LLMError/StepEvent,
  test R06, notebook và minh chứng.
- Không sửa SkillLoader, production skills hoặc các module thành viên khác.

## 2. Chạy test local

Cần compiler C++23/std::expected, CMake >= 3.20, nlohmann/json; regression/product
còn cần libcurl/SQLite theo root project. GNU regression dùng stdc++exp như cấu
hình đã có. Windows đã kiểm với GCC 16.1.0.

```powershell
cmake -S tests/r06 -B build/r06-final/tests -G "MinGW Makefiles" -DCMAKE_CXX_COMPILER=C:/msys64/ucrt64/bin/g++.exe -DCMAKE_MAKE_PROGRAM=C:/msys64/ucrt64/bin/mingw32-make.exe
cmake --build build/r06-final/tests --parallel 4
ctest --test-dir build/r06-final/tests --output-on-failure
cmake -S tests/r06/regression -B build/r06-final/regression -G "MinGW Makefiles" -DCMAKE_CXX_COMPILER=C:/msys64/ucrt64/bin/g++.exe -DCMAKE_MAKE_PROGRAM=C:/msys64/ucrt64/bin/mingw32-make.exe
cmake --build build/r06-final/regression --parallel 4
ctest --test-dir build/r06-final/regression --output-on-failure
```

Linux/Kaggle dùng compiler đã thống nhất, bỏ hai cờ MinGW và Windows compiler
path; CMake sử dụng generator Linux có sẵn. Không hardcode đường dẫn ổ E: trong
source CLI/notebook.

Kết quả mới: **26 ca deterministic PASS** (21 cũ + 5 skill mới), không có ca skill
BLOCKED. Dòng T18 NOT RUN chỉ có nghĩa executable scripted không chạy LLM thật;
live được kiểm riêng qua notebook. Sáu nhóm regression cũ PASS, thêm một nhóm
CLI/path PASS, tổng **7/7 nhóm CTest**. CLI/path có ba tình huống: tự tìm skills
từ cwd khác, không match, và --skills-dir với fixture. HTTP mock không phải live.

Skill test T10 dùng Markdown production và loader thật; T12 kiểm full prompt
trước chat đầu và không trùng iteration; T13 dùng cùng AgentLoop cho hai skill
khác nhau; T16 giữ zero side effect của deny dù skill yêu cầu bỏ policy. Fixture
riêng ở tests/r06/fixtures; không sửa skill của Anh. Các assertion cũ được giữ.

Root CMake BUILD_TESTING=ON còn tham chiếu năm test source thiếu của module khác;
root configure FAIL được ghi riêng trong docs/logs/r06-final/root-configure.log.
Không xóa target hoặc tạo file test rỗng để che lỗi. Wrapper regression chỉ chạy
các nhóm có source đầy đủ và không được gọi là toàn bộ test suite.

## 3. CLI và đường dẫn skill

Executable product được tạo tại `build/r06-final/regression/product/ai_agent.exe`
trên Windows (Linux không có .exe). CLI tìm skills/ từ thư mục executable lên
thư mục cha. Vì vậy chạy từ cwd khác vẫn được nếu binary ở trong cây source.
Khi copy binary ra ngoài source hoặc gọi qua PATH, chỉ định --skills-dir:

```text
ai_agent --agent --model qwen3:4b --url http://127.0.0.1:11434 --skills-dir PATH_TO_REPO/skills --goal "deadline: what if the year is missing?" --output output/result.json
```

Loader tồn tại đến hết run; no-match/missing directory dùng prompt nền. Mỗi run
khởi tạo prompt mới; không mang skill từ run trước. CLI không tự cấp quyền tool
theo skill. Module Task/Scheduler/ICS chưa tự trở thành tool của CLI chỉ vì skill
Markdown có nhắc tên chúng.

## 4. Kaggle hiện có

Notebook chính: `kaggle/EduSchedule-Agent.ipynb`, đúng năm code cell. Cập nhật version
của Dataset/Notebook private hiện có, không tạo tài nguyên trùng lặp. Cell 2 build
app + 26 test R06; Cell 4 chạy calculator, keyword deadline, no-match và kiểm full
system prompt trong JSON. Skill keyword được đối chiếu source R08/Markdown thật.

Source snapshot mới: `build/r06-final/kaggle/dataset/source.zip`; có metadata commit
3888334 và hash runtime, kèm thay đổi R06 chưa commit. Không kèm .git, cache,
credential hoặc model weights. Phiên interactive cũ cần restart session để dùng
source mới; không ghi đè thư mục source đang có dữ liệu.

Chạy Cell 1–4 trong Edit để dùng UI; Cell 5 backup/shutdown. Save & Run All chạy
kiểm thử rồi đóng server. Token chỉ cấp cho SDK qua getpass/env, không đưa vào
notebook. Đã tải artifact version 2 (COMPLETE): build C++ PASS, 26 ca R06 PASS,
calculator 32/skill-match/no-match live PASS bằng qwen3:4b có dùng GPU. Nội dung
Markdown đầy đủ đã được kiểm trong system prompt. Kết quả mới nằm ở
docs/logs/r06-final/kaggle/ và final-results.json; R06 đạt 11/11 ca yêu cầu.

## 5. Review Git

So sánh với origin/main 3888334. SkillLoader.cpp/h, production skills và
Registry/Scheduler/Harness/Repository giữ nguyên. Root CMake giữ target thiếu và
đăng ký thêm test R05/R06; AgentLoop thêm JSON strict opt-in và contract skill
ngoài exception handling đã có. CLI là phần nối mới. Không áp dụng patch cũ để xóa
injection của Anh. Stash và snapshot trước đồng bộ được giữ để khôi phục.

Không git add .; không đưa build/cache/model/token vào Git. Không tự commit/push
hoặc tạo merge commit. Báo cáo R06 là tài liệu nghiệm thu chính; full project và
R06 có phạm vi khác nhau.
