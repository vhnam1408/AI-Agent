/* EduSchedule-Agent Web UI Frontend
 * Student-friendly presentation layer communicating with local adapter -> C++ backend.
 * No scheduling, validation, recovery, repository, or evaluation logic is duplicated here.
 */
(() => {
  'use strict';

  const VN_OFFSET_SEC = 7 * 3600;
  const HOUR_START = 6;
  const HOUR_END = 22;
  const PX_PER_HOUR = 52;
  const DEADLINE_MARKER_HEIGHT = 22;
  const WINDOW_ORDER_ERROR = 'Giờ kết thúc phải lớn hơn giờ bắt đầu.';

  const TOOL_LABELS = {
    calculator: 'Tính toán',
    task_lookup: 'Tra cứu nhiệm vụ',
    task_manager: 'Cập nhật nhiệm vụ',
    task_decomposer: 'Chia nhỏ nhiệm vụ',
    schedule_solver: 'Lập lịch học',
    conflict_checker: 'Kiểm tra xung đột',
    ics_exporter: 'Xuất lịch',
    memory_search: 'Tra cứu thông tin',
    memory_save: 'Lưu thông tin',
    web_search: 'Tìm kiếm tài liệu',
    read_file: 'Đọc tài liệu',
    write_file: 'Lưu tài liệu',
    exec: 'Xử lý tác vụ',
  };

  const STATUS_LABELS = {
    Pending: 'Đang chờ',
    Todo: 'Đang chờ',
    Planned: 'Đang chờ',
    InProgress: 'Đang thực hiện',
    Done: 'Hoàn thành',
    Completed: 'Hoàn thành',
    Blocked: 'Đang bị chặn',
    Missed: 'Đã bỏ lỡ',
    Cancelled: 'Đã hủy',
    Locked: 'Đã khóa',
    Scheduled: 'Đã lập lịch',
    PartiallyScheduled: 'Lập lịch một phần',
    Infeasible: 'Không đủ thời gian',
    Preview: 'Lịch đề xuất',
    Committed: 'Đã lưu',
    NeedsConfirmation: 'Cần xác nhận',
  };

  const PRIORITY_LABELS = {
    High: 'Cao',
    Mid: 'Trung bình',
    Low: 'Thấp',
  };

  const BACKEND_LABELS = {
    offline: 'Chế độ ngoại tuyến',
    local_ollama: 'Trợ lý trên máy',
    kaggle_remote: 'Qwen4 — Colab / Remote',
  };

  const state = {
    data: null,
    activeTab: 'overview',
    calView: 'week',
    calAnchorDate: vnTodayStr(),
    miniMonth: null,
    filters: new Set(['fixed', 'study', 'completed', 'missed', 'locked', 'proposal', 'deadline']),
    extractRows: [],
    chatAttachment: null,
    recoveryPreview: null,
    draggingSession: null,
  };

  // ==================== TIME, LABELS & ERROR FORMATTING ====================
  function pad2(n) { return String(n).padStart(2, '0'); }

  function labelStatus(s) { return STATUS_LABELS[s] || 'Đang chờ'; }
  // All views derive session styling from the persisted status, not wall-clock time.
  function sessionPresentation(s) {
    if (s.status === 'Completed') return { kind: 'completed', css: 'ev-completed', pill: 'pill-online', label: labelStatus(s.status) };
    if (s.status === 'Missed') return { kind: 'missed', css: 'ev-missed', pill: 'pill-offline', label: labelStatus(s.status) };
    if (s.is_locked) return { kind: 'locked', css: 'ev-locked', pill: 'pill-neutral', label: s.status === 'Planned' ? labelStatus('Locked') : labelStatus(s.status) };
    return { kind: 'study', css: 'ev-study', pill: 'pill-primary', label: labelStatus(s.status) };
  }
  function labelPriority(p) { return PRIORITY_LABELS[p] || 'Trung bình'; }
  function labelTool(name) { return TOOL_LABELS[name] || 'Xử lý yêu cầu'; }

  function friendlyError(rawMsg = '', errorCode = '') {
    const code = String(errorCode || '').toUpperCase();
    const msg = String(rawMsg || '');
    const low = msg.toLowerCase();

    if (code === 'WEB_SEARCH_FAILED') {
      if (low.includes('empty_api_result')) return 'Không tìm thấy tài liệu phù hợp. Hãy thử từ khóa khác.';
      return 'Không thể tìm tài liệu trên web. Vui lòng kiểm tra kết nối Internet rồi thử lại.';
    }
    if (code === 'VISION_UNSUPPORTED' || low.includes('vision') || low.includes('hinh anh') || low.includes('hình ảnh')) {
      return 'Trợ lý hiện tại chưa hỗ trợ đọc hình ảnh.';
    }
    if (code === 'AUTH_ERROR' || code === 'AUTHERROR' || low.includes('401') || low.includes('403')
        || low.includes('unauthorized') || low.includes('authentication') || low.includes('xác thực')) {
      return 'Thông tin kết nối chưa chính xác. Vui lòng kiểm tra lại cấu hình.';
    }
    if (code === 'TIMEOUT' || low.includes('timeout') || low.includes('timed out') || low.includes('operation timed out')) {
      return 'Trợ lý AI phản hồi chậm. Vui lòng thử lại sau.';
    }
    if (code === 'OFFLINE_MODE' || code === 'NETWORKERROR' || low.includes('err_ngrok') || low.includes('404')
        || low.includes('ngrok') || low.includes('could not resolve') || low.includes('failed to connect')
        || low.includes('offline') || low.includes('ngoai tuyen') || low.includes('ngoại tuyến')
        || low.includes('unreachable') || low.includes('connection refused')) {
      return 'Trợ lý AI hiện chưa kết nối. Bạn vẫn có thể quản lý nhiệm vụ và lịch học ở chế độ ngoại tuyến.';
    }
    if (code === 'INFEASIBLE' || code === 'NOVALIDSCHEDULE' || low.includes('infeasible')) {
      return 'Không đủ thời gian để hoàn thành tất cả nhiệm vụ trước hạn.';
    }
    if (code === 'DUPLICATE') return 'Nhiệm vụ này đã tồn tại trong danh sách.';
    if (code === 'CYCLE') return 'Thứ tự yêu cầu trước giữa các nhiệm vụ bị lặp vòng. Vui lòng điều chỉnh lại.';
    if (msg === WINDOW_ORDER_ERROR) return WINDOW_ORDER_ERROR;
    if (code === 'SESSION_NOT_PLANNED') return 'Chỉ có thể di chuyển buổi học đang chờ.';
    if (code === 'DURATION_CHANGED') return 'Di chuyển buổi học phải giữ nguyên thời lượng.';
    if (code === 'LOCKED') return 'Buổi học này đã khóa nên không thể di chuyển.';
    if (code === 'CONFIRMATION_REQUIRED') return 'Vui lòng xác nhận trước khi lưu lịch.';
    if (code === 'VALIDATION_FAILED') {
      if (low.includes('fixed event')) return 'Khung giờ này bị trùng với lịch cố định của bạn.';
      if (low.includes('deadline')) return 'Buổi học mới vượt quá hạn nộp của nhiệm vụ.';
      if (low.includes('daily study window') || low.includes('window')) return 'Khung giờ này nằm ngoài giờ học bạn đã chọn.';
      if (low.includes('max') || low.includes('daily')) return 'Khung giờ này vượt quá giới hạn thời gian học mỗi ngày.';
      if (low.includes('overlap')) return 'Khung giờ này bị trùng với một buổi học khác.';
      return 'Lịch đề xuất có xung đột ràng buộc. Vui lòng chọn khung giờ khác.';
    }
    if (code === 'NO_SCHEDULE') return 'Chưa có lịch học đã lưu để xuất tệp.';
    if (code === 'INVALID_TASK') return 'Vui lòng điền đầy đủ tiêu đề và thời lượng hợp lệ lớn hơn 0.';
    if (code === 'INVALID') return 'Thời gian bắt đầu phải trước thời gian kết thúc.';
    return 'Đã xảy ra sự cố. Vui lòng thử lại.';
  }

  function translateReason(reason) {
    const r = String(reason || '');
    const low = r.toLowerCase();
    if (!r) return '';
    if (low.includes('still needs')) {
      const m = r.match(/still needs\s+(\d+)\s+minutes/i);
      return m ? `Còn thiếu ${m[1]} phút học chưa thể xếp trước hạn.` : 'Không đủ thời gian để xếp hết các nhiệm vụ trước hạn.';
    }
    if (low.includes('outside the daily study window')) return 'Có buổi học nằm ngoài khung giờ rảnh bạn đang chọn.';
    if (low.includes('depends on')) return 'Nhiệm vụ phụ thuộc cần được hoàn thành sau nhiệm vụ yêu cầu trước.';
    if (low.includes('recovered')) {
      const m = r.match(/recovered\s+(\d+)\s+minutes/i);
      return m ? `Đã sắp xếp bù ${m[1]} phút học.` : 'Đã tạo phương án học bù.';
    }
    if (low.includes('confirmation is required')) return 'Lịch đề xuất chỉ được lưu sau khi bạn bấm xác nhận.';
    if (low.includes('no schedule conflicts')) return 'Không phát hiện xung đột lịch học.';
    if (low.includes('score=') || low.includes('importance=') || low.includes('slack minutes=') || low.includes('minutes until deadline=')) {
      return ''; // Ẩn điểm heuristic nội bộ khỏi giao diện sinh viên
    }
    return '';
  }

  function vnParts(utcSec) {
    const d = new Date((Number(utcSec) + VN_OFFSET_SEC) * 1000);
    return {
      y: d.getUTCFullYear(),
      m: d.getUTCMonth() + 1,
      d: d.getUTCDate(),
      hh: d.getUTCHours(),
      mm: d.getUTCMinutes(),
      dow: d.getUTCDay(),
    };
  }

  function vnTodayStr() {
    const p = vnParts(Math.floor(Date.now() / 1000));
    return `${p.y}-${pad2(p.m)}-${pad2(p.d)}`;
  }

  function vnDateToUtcSec(dateStr, timeStr = '00:00') {
    if (!dateStr) return null;
    const [y, m, d] = dateStr.split('-').map(Number);
    const [hh, mm] = (timeStr || '00:00').split(':').map(Number);
    if (!y || !m || !d) return null;
    return Math.floor(Date.UTC(y, m - 1, d, hh || 0, mm || 0, 0) / 1000) - VN_OFFSET_SEC;
  }

  function addDaysStr(dateStr, delta) {
    const [y, m, d] = dateStr.split('-').map(Number);
    const dt = new Date(Date.UTC(y, m - 1, d + delta));
    return `${dt.getUTCFullYear()}-${pad2(dt.getUTCMonth() + 1)}-${pad2(dt.getUTCDate())}`;
  }

  function getMondayStr(dateStr) {
    const [y, m, d] = dateStr.split('-').map(Number);
    const dt = new Date(Date.UTC(y, m - 1, d));
    const dow = dt.getUTCDay();
    const diff = dow === 0 ? -6 : 1 - dow;
    return addDaysStr(dateStr, diff);
  }

  function fmtDateTimeVN(utcSec) {
    if (utcSec == null) return 'Chưa có hạn';
    const p = vnParts(utcSec);
    return `${pad2(p.d)}/${pad2(p.m)}/${p.y} ${pad2(p.hh)}:${pad2(p.mm)}`;
  }

  function fmtTimeVN(utcSec) {
    const p = vnParts(utcSec);
    return `${pad2(p.hh)}:${pad2(p.mm)}`;
  }

  function fmtDateVN(dateStr) {
    const [y, m, d] = dateStr.split('-');
    return `${d}/${m}/${y}`;
  }

  function fmtShortDueVN(utcSec, todayStr = vnTodayStr()) {
    if (utcSec == null) return 'Chưa có hạn';
    const p = vnParts(utcSec);
    const dateStr = `${p.y}-${pad2(p.m)}-${pad2(p.d)}`;
    const hm = `${pad2(p.hh)}:${pad2(p.mm)}`;
    if (dateStr === todayStr) return `Hôm nay ${hm}`;
    if (dateStr === addDaysStr(todayStr, -1)) return `Hôm qua ${hm}`;
    if (dateStr === addDaysStr(todayStr, 1)) return `Ngày mai ${hm}`;
    return `${pad2(p.d)}/${pad2(p.m)} ${hm}`;
  }

  function fmtTopbarTodayVN() {
    const p = vnParts(Math.floor(Date.now() / 1000));
    const dowLabel = p.dow === 0 ? 'CN' : `Thứ ${p.dow + 1}`;
    return `${dowLabel}, ${pad2(p.d)}/${pad2(p.m)}/${p.y}`;
  }

  function minsToTimeInput(mins) {
    const m = Math.max(0, Math.min(1439, Number(mins || 0)));
    return `${pad2(Math.floor(m / 60))}:${pad2(m % 60)}`;
  }

  function parseStrictTime24(str) {
    const raw = String(str || '').trim();
    const m = raw.match(/^([01]?\d|2[0-3]):([0-5]\d)$/);
    if (!m) return null;
    return Number(m[1]) * 60 + Number(m[2]);
  }

  function timeInputToMins(str, fallback) {
    const parsed = parseStrictTime24(str);
    return parsed === null ? fallback : parsed;
  }

  function esc(str) {
    return String(str ?? '')
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;')
      .replace(/'/g, '&#39;');
  }

  function userAskedForCode(promptText) {
    return /\b(json|code|mã nguồn|lập trình|python|c\+\+|html|css|sql|snippet|cấu trúc dữ liệu)\b/i.test(String(promptText || ''));
  }

  function formatStructuredJsonReply(rawText, prevUserPrompt) {
    const trimmed = String(rawText || '').trim();
    if (!trimmed || userAskedForCode(prevUserPrompt)) return null;
    if (!((trimmed.startsWith('{') && trimmed.endsWith('}')) || (trimmed.startsWith('[') && trimmed.endsWith(']')))) {
      return null;
    }
    try {
      const obj = JSON.parse(trimmed);
      if (Array.isArray(obj)) {
        if (!obj.length) return '<p style="margin:4px 0">Không tìm thấy mục nào phù hợp.</p>';
        return '<ul style="margin:4px 0 4px 18px;padding:0">' + obj.map(it => {
          if (it && typeof it === 'object') {
            const title = it.title || it.summary || it.name || it.course || 'Mục';
            const sub = it.duration_minutes ? ` (${it.duration_minutes} phút)` : (it.remaining_minutes ? ` (${it.remaining_minutes} phút)` : '');
            return `<li><strong>${esc(title)}</strong>${esc(sub)}</li>`;
          }
          return `<li>${esc(it)}</li>`;
        }).join('') + '</ul>';
      }
      if (obj && typeof obj === 'object') {
        const st = String(obj.status || '').toLowerCase();
        if ((st === 'success' || st === 'scheduled') && obj.duration_minutes) {
          return `<p style="margin:4px 0">Đã lên lịch học thành công trong <strong>${esc(obj.duration_minutes)} phút</strong>.</p>`;
        }
        if (st === 'infeasible') {
          return '<p style="margin:4px 0">Không đủ thời gian để hoàn thành tất cả nhiệm vụ trước hạn.</p>';
        }
        if (obj.final_answer) {
          return renderMarkdownSafe(obj.final_answer);
        }
        if (obj.message && typeof obj.message === 'string') {
          return `<p style="margin:4px 0">${esc(obj.message)}</p>`;
        }
        const rows = [];
        if (obj.status) rows.push(`<li><strong>Trạng thái:</strong> ${esc(labelStatus(obj.status))}</li>`);
        if (obj.duration_minutes != null) rows.push(`<li><strong>Thời lượng:</strong> ${esc(obj.duration_minutes)} phút</li>`);
        if (obj.result != null) rows.push(`<li><strong>Kết quả:</strong> ${esc(obj.result)}</li>`);
        if (rows.length) return `<ul style="margin:4px 0 4px 18px;padding:0">${rows.join('')}</ul>`;
      }
    } catch {
      return null;
    }
    return null;
  }

  function renderMarkdownSafe(text) {
    const raw = String(text ?? '');
    const codeBlocks = [];
    let safe = raw.replace(/```([\w-]*)\n([\s\S]*?)```/g, (_, lang, code) => {
      const idx = codeBlocks.length;
      codeBlocks.push(`<pre class="code-box"><code>${esc(code.trimEnd())}</code></pre>`);
      return `\u0000CODE${idx}\u0000`;
    });

    const lines = safe.split(/\r?\n/);
    const out = [];
    let inList = false;
    let tableBuf = [];

    const inlineMd = (s) => esc(s)
      .replace(/`([^`]+)`/g, '<code>$1</code>')
      .replace(/\*\*([^*]+)\*\*/g, '<strong>$1</strong>')
      .replace(/\*([^*]+)\*/g, '<em>$1</em>');

    const flushTable = () => {
      if (!tableBuf.length) return;
      const rows = tableBuf.map(r => r.replace(/^\||\|$/g, '').split('|').map(c => c.trim()));
      const isSep = rows.length > 1 && rows[1].every(c => /^:?-{2,}:?$/.test(c));
      let html = '<div class="table-wrap"><table class="data-table compact-table">';
      if (isSep) {
        html += '<thead><tr>' + rows[0].map(c => `<th>${inlineMd(c)}</th>`).join('') + '</tr></thead><tbody>';
        for (let i = 2; i < rows.length; i++) {
          html += '<tr>' + rows[i].map(c => `<td>${inlineMd(c)}</td>`).join('') + '</tr>';
        }
        html += '</tbody>';
      } else {
        html += '<tbody>' + rows.map(r => '<tr>' + r.map(c => `<td>${inlineMd(c)}</td>`).join('') + '</tr>').join('') + '</tbody>';
      }
      html += '</table></div>';
      out.push(html);
      tableBuf = [];
    };

    for (const line of lines) {
      if (line.trim().startsWith('|') && line.trim().endsWith('|')) {
        if (inList) { out.push('</ul>'); inList = false; }
        tableBuf.push(line.trim());
        continue;
      }
      flushTable();
      if (/^\u0000CODE\d+\u0000$/.test(line.trim())) {
        if (inList) { out.push('</ul>'); inList = false; }
        out.push(line.trim());
      } else if (/^\s*[-*]\s+/.test(line)) {
        if (!inList) { out.push('<ul style="margin:6px 0 6px 18px;padding:0">'); inList = true; }
        out.push(`<li>${inlineMd(line.replace(/^\s*[-*]\s+/, ''))}</li>`);
      } else if (/^#{1,3}\s+/.test(line)) {
        if (inList) { out.push('</ul>'); inList = false; }
        out.push(`<div style="font-weight:700;margin:8px 0 4px">${inlineMd(line.replace(/^#{1,3}\s+/, ''))}</div>`);
      } else if (line.trim() === '') {
        if (inList) { out.push('</ul>'); inList = false; }
      } else {
        if (inList) { out.push('</ul>'); inList = false; }
        out.push(`<p style="margin:4px 0">${inlineMd(line)}</p>`);
      }
    }
    flushTable();
    if (inList) out.push('</ul>');

    return out.join('').replace(/\u0000CODE(\d+)\u0000/g, (_, idx) => codeBlocks[Number(idx)] || '');
  }

  // ==================== API & UI UTILITIES ====================
  async function apiGet(url) {
    for (let attempt = 0; attempt < 2; attempt++) {
      try {
        const resp = await fetch(url, { cache: 'no-store' });
        return await resp.json();
      } catch {
        if (attempt === 1) return { ok: false, error_code: 'NETWORKERROR', error: 'Không kết nối được tới máy chủ cục bộ.' };
        await new Promise(r => setTimeout(r, 150));
      }
    }
  }

  async function apiPost(url, body = {}) {
    for (let attempt = 0; attempt < 2; attempt++) {
      try {
        const resp = await fetch(url, {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify(body),
        });
        return await resp.json();
      } catch {
        if (attempt === 1 || body.op === 'fixed_event_create') return { ok: false, error_code: 'NETWORKERROR', error: 'Không kết nối được tới máy chủ cục bộ.' };
        await new Promise(r => setTimeout(r, 150));
      }
    }
  }

  function toast(msg, kind = 'info') {
    const wrap = document.getElementById('toast-container');
    const el = document.createElement('div');
    el.className = `toast ${kind === 'error' ? 'error' : kind === 'success' ? 'success' : ''}`;
    el.textContent = msg;
    wrap.appendChild(el);
    setTimeout(() => el.remove(), 4200);
  }

  function openModal(title, htmlContent) {
    document.getElementById('modal-title').textContent = title;
    document.getElementById('modal-body').innerHTML = htmlContent;
    document.getElementById('modal-root').classList.remove('hidden');
  }

  function closeModal() {
    document.getElementById('modal-root').classList.add('hidden');
  }

  const TAB_TITLES = {
    overview: 'Tổng quan',
    tasks: 'Nhiệm vụ & Trích xuất',
    calendar: 'Lịch học & Xuất ICS',
    recovery: 'Phục hồi & Giả định',
  };

  function setCopilotOpen(open) {
    const shell = document.getElementById('app-shell');
    const toggleBtn = document.getElementById('btn-toggle-copilot');
    const backdrop = document.getElementById('copilot-backdrop');
    if (!shell) return;
    const isNarrow = window.innerWidth <= 1280;
    if (isNarrow) {
      shell.classList.toggle('copilot-open', open);
      shell.classList.remove('copilot-collapsed');
      if (backdrop) backdrop.classList.toggle('hidden', !open);
    } else {
      shell.classList.toggle('copilot-collapsed', !open);
      shell.classList.remove('copilot-open');
      if (backdrop) backdrop.classList.add('hidden');
    }
    if (toggleBtn) toggleBtn.setAttribute('aria-pressed', open ? 'true' : 'false');
    if (open) {
      setTimeout(() => document.getElementById('chat-input')?.focus(), 80);
    }
  }

  function closeMobileSidebar() {
    document.getElementById('app-shell')?.classList.remove('sidebar-open');
    document.getElementById('sidebar-backdrop')?.classList.add('hidden');
  }

  function switchTab(tab) {
    if (tab === 'assistant') {
      closeMobileSidebar();
      setCopilotOpen(true);
      return;
    }
    state.activeTab = tab;
    document.querySelectorAll('.nav-tab').forEach(btn => {
      const on = btn.dataset.tab === tab;
      btn.classList.toggle('active', on);
      btn.setAttribute('aria-selected', on ? 'true' : 'false');
    });
    document.querySelectorAll('.tab-panel').forEach(sec => {
      sec.classList.toggle('active', sec.id === `tab-${tab}`);
    });
    const pageTitle = document.getElementById('workspace-page-title');
    if (pageTitle && TAB_TITLES[tab]) pageTitle.textContent = TAB_TITLES[tab];
    closeMobileSidebar();
    if (tab === 'calendar') renderCalendar();
  }

  function taskTitleMap() {
    const map = new Map();
    for (const t of (state.data?.tasks || [])) map.set(t.id, t);
    return map;
  }

  // ==================== STATE LOAD & RENDER ====================
  function syncStudyWindowInputs(w = {}) {
    for (const [startId, endId, maxId] of [
      ['inp-win-start', 'inp-win-end', 'inp-max-daily'],
      ['wi-win-start', 'wi-win-end', 'wi-max-daily'],
    ]) {
      document.getElementById(startId).value = minsToTimeInput(w.start_minutes ?? 480);
      document.getElementById(endId).value = minsToTimeInput(w.end_minutes ?? 1320);
      document.getElementById(maxId).value = w.max_daily_study_minutes ?? '';
    }
  }

  async function loadState(silent = false) {
    const res = await apiGet('/api/state');
    if (!res.ok) {
      toast(friendlyError(res.error, res.error_code), 'error');
      return;
    }
    const datasetChanged = state.data?.dataset !== res.dataset;
    state.data = res;
    if (!state.miniMonth) {
      const [y, m] = state.calAnchorDate.split('-').map(Number);
      state.miniMonth = { year: y, month: m - 1 };
    }
    renderHeader();
    renderOverview();
    renderChat();
    renderTasks();
    renderCalendar();
    renderRecoveryTab();
    renderAdvancedDrawer();
    if (!silent || datasetChanged) syncStudyWindowInputs(res.study_window);
  }

  function renderHeader() {
    const d = state.data;
    const dsLabel = d.dataset === 'demo_scheduling'
      ? 'Mẫu lập lịch'
      : d.dataset === 'demo_recovery' ? 'Mẫu phục hồi' : 'Dữ liệu chính';
    const dsBadge = document.getElementById('hdr-dataset-badge');
    dsBadge.textContent = dsLabel;
    dsBadge.className = `pill ${d.dataset === 'primary' ? 'pill-neutral' : 'pill-primary'} pill-xs`;

    const todayEl = document.getElementById('topbar-today-label');
    if (todayEl) todayEl.textContent = fmtTopbarTodayVN();

    const probe = d.probe || {};
    const aiPill = document.getElementById('hdr-ai-pill');
    const backend = d.backend_config?.backend || 'offline';
    if (backend === 'offline') {
      aiPill.textContent = 'Ngoại tuyến';
      aiPill.className = 'pill pill-offline';
    } else if (probe.reachable) {
      aiPill.textContent = backend === 'kaggle_remote' ? 'Trợ lý trực tuyến' : 'Trợ lý trên máy';
      aiPill.className = 'pill pill-online';
    } else {
      aiPill.textContent = 'Chưa kết nối';
      aiPill.className = 'pill pill-danger';
    }
  }

  // ==================== TAB 1: TỔNG QUAN ====================
  function renderChecklistRows(items, bucket, todayStr) {
    if (!items.length) {
      if (bucket === 'missed') return '<div class="check-empty">Không có nhiệm vụ bỏ lỡ.</div>';
      if (bucket === 'today') return '<div class="check-empty">Hôm nay chưa có nhiệm vụ đến hạn.</div>';
      if (bucket === 'upcoming') return '<div class="check-empty">Chưa có nhiệm vụ sắp tới.</div>';
      return '';
    }
    const dueCls = bucket === 'missed' ? 'due-missed' : bucket === 'today' ? 'due-today' : 'due-upcoming';
    return items.map(t => {
      const isDone = t.status === 'Done';
      const metaParts = [t.course_id || 'Chung', `${t.remaining_minutes ?? t.estimated_minutes ?? 0} phút`];
      if (!isDone && t.priority === 'High') metaParts.push('Ưu tiên cao');
      return `
        <div class="check-row ${isDone ? 'is-done' : ''}">
          <input type="checkbox" class="check-box" data-check-task="${esc(t.id)}" ${isDone ? 'checked' : ''} aria-label="Đánh dấu hoàn thành ${esc(t.title)}" />
          <div class="check-body" data-open-task="${esc(t.id)}">
            <div class="check-title">${esc(t.title)}</div>
            <div class="check-meta">${esc(metaParts.join(' · '))}</div>
          </div>
          <span class="check-due ${isDone ? 'due-upcoming' : dueCls}">${esc(fmtShortDueVN(t.deadline_utc_seconds, todayStr))}</span>
        </div>
      `;
    }).join('');
  }

  function renderOverviewChecklist() {
    const d = state.data || {};
    const nowSec = Math.floor(Date.now() / 1000);
    const todayStr = vnTodayStr();
    const prioRank = { High: 0, Mid: 1, Low: 2 };

    const todaySessionTaskIds = new Set();
    for (const s of (d.schedule?.study_sessions || [])) {
      if (s.status === 'Cancelled' || s.start_utc_seconds == null) continue;
      const p = vnParts(s.start_utc_seconds);
      const sDate = `${p.y}-${pad2(p.m)}-${pad2(p.d)}`;
      if (sDate === todayStr && s.task_id) todaySessionTaskIds.add(s.task_id);
    }

    const missed = [];
    const today = [];
    const upcoming = [];
    const done = [];

    for (const t of (d.tasks || [])) {
      if (t.status === 'Cancelled') continue;
      if (t.status === 'Done') {
        done.push(t);
        continue;
      }
      const hasDl = t.deadline_utc_seconds != null;
      let dlDateStr = '';
      if (hasDl) {
        const p = vnParts(t.deadline_utc_seconds);
        dlDateStr = `${p.y}-${pad2(p.m)}-${pad2(p.d)}`;
      }
      if (hasDl && t.deadline_utc_seconds < nowSec) {
        missed.push(t);
      } else if (dlDateStr === todayStr || todaySessionTaskIds.has(t.id) || (t.status === 'InProgress' && !hasDl)) {
        today.push(t);
      } else {
        upcoming.push(t);
      }
    }

    missed.sort((a, b) => a.deadline_utc_seconds - b.deadline_utc_seconds);
    const byDueThenPrio = (a, b) => {
      const ad = a.deadline_utc_seconds ?? Number.POSITIVE_INFINITY;
      const bd = b.deadline_utc_seconds ?? Number.POSITIVE_INFINITY;
      if (ad !== bd) return ad - bd;
      return (prioRank[a.priority] ?? 1) - (prioRank[b.priority] ?? 1);
    };
    today.sort(byDueThenPrio);
    upcoming.sort(byDueThenPrio);
    done.sort(byDueThenPrio);

    document.getElementById('cnt-missed').textContent = missed.length;
    document.getElementById('cnt-today').textContent = today.length;
    document.getElementById('cnt-upcoming').textContent = upcoming.length;
    document.getElementById('cnt-done').textContent = done.length;

    document.getElementById('checklist-missed').innerHTML = renderChecklistRows(missed, 'missed', todayStr);
    document.getElementById('checklist-today').innerHTML = renderChecklistRows(today, 'today', todayStr);
    document.getElementById('checklist-upcoming').innerHTML = renderChecklistRows(upcoming, 'upcoming', todayStr);
    document.getElementById('checklist-done').innerHTML = renderChecklistRows(done, 'done', todayStr);
    document.getElementById('checklist-done-details').classList.toggle('hidden', done.length === 0);
  }

  function renderOverview() {
    const d = state.data;
    const k = d.kpis || {};
    document.getElementById('kpi-total-tasks').textContent = k.total_tasks ?? 0;
    document.getElementById('kpi-pending-tasks').textContent = k.pending_tasks ?? 0;
    document.getElementById('kpi-confirmed-sessions').textContent = k.confirmed_sessions ?? 0;
    document.getElementById('kpi-pending-proposals').textContent = k.pending_proposals ?? 0;

    const cfg = d.backend_config || {};
    const probe = d.probe || {};
    document.getElementById('sel-backend').value = cfg.backend || 'offline';

    const statusBox = document.getElementById('backend-status-box');
    const summaryEl = document.getElementById('conn-summary-status');
    if (cfg.backend === 'offline') {
      statusBox.innerHTML = `<strong>Đang dùng chế độ ngoại tuyến</strong><br/>` +
        `<span class="muted">Trợ lý AI hiện chưa kết nối. Bạn vẫn có thể quản lý nhiệm vụ, lập lịch học và xuất tệp lịch bình thường.</span>`;
      if (summaryEl) {
        summaryEl.textContent = 'Chế độ ngoại tuyến';
        summaryEl.style.color = 'var(--muted)';
      }
    } else if (probe.reachable) {
      const visionNote = probe.supports_vision ? 'Hỗ trợ đọc hình ảnh' : 'Chưa hỗ trợ đọc hình ảnh';
      statusBox.innerHTML = `<strong style="color:var(--green)">Trợ lý AI đã sẵn sàng</strong> (${esc(BACKEND_LABELS[cfg.backend] || 'Trực tuyến')})<br/>` +
        `<span class="muted">Hỗ trợ trò chuyện &amp; lập kế hoạch tự động · ${visionNote}</span>`;
      if (summaryEl) {
        summaryEl.textContent = `Trực tuyến · ${BACKEND_LABELS[cfg.backend] || 'AI'}`;
        summaryEl.style.color = 'var(--green)';
      }
    } else {
      const friendly = friendlyError(probe.error || probe.message, probe.error_code);
      statusBox.innerHTML = `<strong style="color:var(--red)">Chưa kết nối được trợ lý AI</strong><br/>` +
        `<span class="muted">${esc(friendly)}</span>`;
      if (summaryEl) {
        summaryEl.textContent = 'Chưa kết nối';
        summaryEl.style.color = 'var(--red)';
      }
    }

    document.querySelectorAll('.dataset-btn').forEach(btn => {
      btn.classList.toggle('active', btn.dataset.dataset === d.dataset);
    });
    document.getElementById('btn-reseed-demo').classList.toggle('hidden', d.dataset === 'primary');

    // Coastal banner daily progress
    const activeTasks = (d.tasks || []).filter(t => t.status !== 'Cancelled');
    const totalCount = activeTasks.length;
    const doneCount = activeTasks.filter(t => t.status === 'Done').length;
    const pendingCount = totalCount - doneCount;
    const pct = totalCount ? Math.round((doneCount / totalCount) * 100) : 0;
    const progText = document.getElementById('banner-progress-text');
    const progPct = document.getElementById('banner-progress-pct');
    const progFill = document.getElementById('banner-progress-fill');
    const bannerSub = document.getElementById('banner-subtitle');
    if (progText) progText.textContent = `${doneCount}/${totalCount} nhiệm vụ đã xong`;
    if (progPct) progPct.textContent = `${pct}%`;
    if (progFill) progFill.style.width = `${pct}%`;
    if (bannerSub) {
      if (totalCount === 0) {
        bannerSub.textContent = 'Thêm nhiệm vụ đầu tiên hoặc tải thời khóa biểu để bắt đầu nhé.';
      } else if (pendingCount === 0) {
        bannerSub.textContent = 'Tuyệt vời! Bạn đã hoàn thành toàn bộ nhiệm vụ hiện có.';
      } else {
        bannerSub.textContent = `Bạn còn ${pendingCount} nhiệm vụ đang chờ — hoàn thành từng mục một nhé.`;
      }
    }

    // Interactive 3-bucket task checklist
    renderOverviewChecklist();

    // Confirmed upcoming sessions (minimal hairline list)
    const tMap = taskTitleMap();
    const sessions = (d.schedule?.study_sessions || []).slice().sort((a, b) => a.start_utc_seconds - b.start_utc_seconds).slice(0, 7);
    const sesWrap = document.getElementById('overview-sessions');
    const emptyArt = `
      <svg class="empty-coastal-art" viewBox="0 0 96 64" fill="none" aria-hidden="true">
        <path d="M8 46C22 36 36 52 52 44C66 36 78 46 88 40L88 58L8 58Z" fill="#E3F4F8"/>
        <path d="M8 50C24 42 40 56 58 49C72 44 80 50 88 47" stroke="#189AB4" stroke-width="2" stroke-linecap="round" opacity="0.55"/>
        <path d="M46 18C35 18 26 26.2 26 36.2C26 39.2 27 42 28.6 44.4L38 48H54L63.4 44.4C65 42 66 39.2 66 36.2C66 26.2 57 18 46 18Z" fill="#FBF0E2" stroke="#D5C2A8" stroke-width="1.6"/>
        <path d="M46 18V48M38 48L34.5 22.8M54 48L57.5 22.8" stroke="#D5C2A8" stroke-width="1.2" opacity="0.75"/>
        <path d="M72 24L73.6 27.6L77.5 28L74.5 30.6L75.4 34.4L72 32.4L68.6 34.4L69.5 30.6L66.5 28L70.4 27.6Z" fill="#E06D53" opacity="0.82"/>
      </svg>`;
    sesWrap.innerHTML = sessions.length ? sessions.map(s => {
      const task = tMap.get(s.task_id);
      const { pill: pillCls, label: statusText } = sessionPresentation(s);
      return `
        <div class="minimal-row" data-session-id="${esc(s.id)}">
          <div style="min-width:0">
            <div class="check-title">${esc(task ? task.title : 'Buổi tự học')}</div>
            <div class="check-meta">${fmtDateTimeVN(s.start_utc_seconds)} – ${fmtTimeVN(s.end_utc_seconds)}${s.is_locked ? ' · Đã khóa' : ''}</div>
          </div>
          <span class="pill ${pillCls} pill-xs">${esc(statusText)}</span>
        </div>
      `;
    }).join('') : `<div class="minimal-empty">${emptyArt}<div>Chưa có buổi học đã xác nhận.</div><button class="btn btn-outline btn-sm mt-8" data-goto-tab="calendar">Lập lịch ngay</button></div>`;
  }

  // ==================== TAB 2: TRỢ LÝ AI ====================
  function renderChat() {
    const d = state.data;
    const probe = d.probe || {};
    const backend = d.backend_config?.backend || 'offline';
    const cap = document.getElementById('chat-capability-badge');
    if (backend === 'offline') {
      cap.textContent = 'Chế độ ngoại tuyến';
      cap.className = 'pill pill-offline';
    } else if (probe.reachable) {
      cap.textContent = probe.supports_vision ? 'Sẵn sàng · Hỗ trợ ảnh' : 'Sẵn sàng · Văn bản';
      cap.className = 'pill pill-online';
    } else {
      cap.textContent = 'Chưa kết nối';
      cap.className = 'pill pill-danger';
    }

    const box = document.getElementById('chat-messages');
    const history = d.chat_history || [];
    if (!history.length) {
      box.innerHTML = `<div class="muted small" style="text-align:center;margin:auto;max-width:520px">
        Xin chào! Hãy nhập yêu cầu học tập bằng tiếng Việt hoặc chọn nhanh một gợi ý phía trên.<br/>
        Trợ lý có thể hỗ trợ tính toán thời gian, tra cứu nhiệm vụ, lập lịch học và kiểm tra xung đột cho bạn.
      </div>`;
      return;
    }

    box.innerHTML = history.map((m, idx) => {
      if (m.role === 'user') {
        return `<div class="msg msg-user">${esc(m.content).replace(/\n/g, '<br/>')}</div>`;
      }
      if (m.role === 'error') {
        const msgText = friendlyError(m.content, m.error_code);
        return `<div class="msg msg-error">
          <div>${esc(msgText)}</div>
          <div class="btn-group mt-8">
            <button class="btn btn-outline btn-xs" data-chat-action="retry-probe">Kiểm tra kết nối</button>
          </div>
        </div>`;
      }

      // Friendly collapsed activity summary (no raw JSON args/results)
      const toolEvents = (m.events || []).filter(e => e?.decision?.tool_name || e?.action_name);
      const activityHtml = toolEvents.length ? `
        <details class="activity-details">
          <summary>Chi tiết hoạt động (${toolEvents.length} bước)</summary>
          <ul class="activity-list">
            ${toolEvents.map(ev => {
              const tName = ev.decision?.tool_name || ev.action_name;
              const tOk = ev.tool_result ? ev.tool_result.success !== false : !ev.error_message;
              return `<li><span>${esc(labelTool(tName))}</span><span class="pill ${tOk ? 'pill-online' : 'pill-danger'}">${tOk ? 'Hoàn tất' : 'Chưa thành công'}</span></li>`;
            }).join('')}
          </ul>
        </details>
      ` : '';

      const propHtml = m.proposal && m.proposal.proposed_schedule ? `
        <div class="tool-card" style="border:1px dashed var(--primary);background:var(--primary-soft);margin-top:8px">
          <strong>Lịch đề xuất (${esc(labelStatus(m.proposal.status))})</strong>
          <div class="muted">Số buổi tự học dự kiến: ${(m.proposal.proposed_schedule.study_sessions || []).length} buổi</div>
          <div class="btn-group mt-8">
            <button class="btn btn-outline btn-xs" data-chat-action="view-cal">Xem trên lịch</button>
            <button class="btn btn-primary btn-xs" data-chat-action="confirm-prop">Xác nhận &amp; Lưu</button>
            <button class="btn btn-outline btn-xs" data-chat-action="reject-prop">Từ chối</button>
          </div>
        </div>
      ` : '';

      const prevUser = idx > 0 && history[idx - 1].role === 'user' ? history[idx - 1].content : '';
      const structuredHtml = formatStructuredJsonReply(m.content, prevUser);
      const bodyHtml = structuredHtml || renderMarkdownSafe(m.content);

      return `
        <div class="msg msg-assistant">
          ${activityHtml}
          <div class="md-body">${bodyHtml}</div>
          ${propHtml}
          <div class="msg-meta">
            <button class="btn btn-ghost btn-xs" data-copy-msg="${idx}">Sao chép</button>
          </div>
        </div>
      `;
    }).join('');
    box.scrollTop = box.scrollHeight;
  }

  // ==================== TAB 3: NHIỆM VỤ & TRÍCH XUẤT ====================
  function renderTasks() {
    const tasks = state.data?.tasks || [];
    const tMap = taskTitleMap();
    const q = (document.getElementById('task-search').value || '').trim().toLowerCase();
    const stFilter = document.getElementById('task-filter-status').value;
    const prFilter = document.getElementById('task-filter-priority').value;

    const filtered = tasks.filter(t => {
      if (stFilter && t.status !== stFilter) return false;
      if (prFilter && t.priority !== prFilter) return false;
      if (q) {
        const hay = `${t.course_id} ${t.title}`.toLowerCase();
        if (!hay.includes(q)) return false;
      }
      return true;
    });

    const tbody = document.getElementById('tasks-tbody');
    if (!filtered.length) {
      tbody.innerHTML = '<tr><td colspan="8" class="muted" style="text-align:center;padding:18px">Chưa có nhiệm vụ nào phù hợp.</td></tr>';
    } else {
      tbody.innerHTML = filtered.map(t => {
        const prioCls = t.priority === 'High' ? 'pill-danger' : t.priority === 'Mid' ? 'pill-primary' : 'pill-neutral';
        const stCls = t.status === 'Done' ? 'pill-online' : t.status === 'Blocked' ? 'pill-danger' : 'pill-neutral';
        const depNames = (t.dependencies || []).map(id => tMap.get(id)?.title || id);
        return `
          <tr>
            <td><strong>${esc(t.course_id || 'Chung')}</strong></td>
            <td>${esc(t.title)}</td>
            <td><span class="pill ${prioCls}">${esc(labelPriority(t.priority))}</span></td>
            <td>${t.remaining_minutes}/${t.estimated_minutes} phút</td>
            <td>${fmtDateTimeVN(t.deadline_utc_seconds)}</td>
            <td>${depNames.length ? esc(depNames.join(', ')) : '<span class="muted">—</span>'}</td>
            <td><span class="pill ${stCls}">${esc(labelStatus(t.status))}</span></td>
            <td>
              <div class="btn-group">
                <button class="btn btn-outline btn-xs" data-task-edit="${esc(t.id)}">Sửa</button>
                <button class="btn btn-outline btn-xs" data-task-done="${esc(t.id)}">${t.status === 'Done' ? 'Mở lại' : 'Xong'}</button>
                <button class="btn btn-danger btn-xs" data-task-del="${esc(t.id)}">Xóa</button>
              </div>
            </td>
          </tr>
        `;
      }).join('');
    }
    renderExtractTable();
  }

  function visionDetails(it) {
    const text = (it.evidence || it.title || '').toLowerCase();
    const day = text.match(/(?:thứ\s*|(?:^|\s)t)([2-7]|hai|ba|tư|năm|sáu|bảy)(?!\d)|chủ nhật|\bcn\b/u);
    const names = ['hai','ba','tư','năm','sáu','bảy'];
    const weekday = Number.isInteger(it.weekday) && it.weekday >= 2 && it.weekday <= 8 ? String(it.weekday) : !day ? '' : !day[1] ? '8' : String(Number(day[1]) || names.indexOf(day[1])+2);
    const range = text.match(/(?:^|\D)([01]?\d|2[0-3])[:h]([0-5]\d)\s*(?:đến|[-–—])\s*([01]?\d|2[0-3])[:h]([0-5]\d)/u);
    return { weekday,
      start: range ? pad2(+range[1])+':'+range[2] : '',
      end: range ? pad2(+range[3])+':'+range[4] : '' };
  }

  const weekdayOf = date => (new Date(date+'T00:00:00Z').getUTCDay() || 7) + 1;
  function resetConfirmation() {
    document.getElementById('chk-confirm-extract').checked = false;
  }

  function renderExtractTable() {
    const tbody = document.getElementById('extract-tbody');
    if (!state.extractRows.length) {
      tbody.innerHTML = '<tr><td colspan="8" class="muted small" style="text-align:center;padding:12px">Chưa có mục nào cần duyệt. Hãy trích xuất thông tin hoặc bấm "+ Thêm dòng".</td></tr>';
      return;
    }
    tbody.innerHTML = state.extractRows.map((r, i) => `
      <tr data-ex-idx="${i}">
        <td>
          <select class="input" data-ex-field="kind">
            <option value="assignment" ${r.kind === 'assignment' ? 'selected' : ''}>Bài tập</option>
            <option value="exam" ${r.kind === 'exam' ? 'selected' : ''}>Kiểm tra</option>
            <option value="class" ${r.kind === 'class' ? 'selected' : ''}>Lịch cố định</option>
          </select>
        </td>
        <td><textarea class="input" rows="3" data-ex-field="course" aria-label="Môn học">${esc(r.course)}</textarea></td>
        <td><textarea class="input" rows="3" data-ex-field="title" aria-label="Tiêu đề">${esc(r.title)}</textarea>
          <div class="review-error small" role="status">${esc(r.error || '')}</div></td>
        <td>${r.kind === 'class' ? '<select class="input" data-ex-field="weekday" aria-label="Thứ"><option value="">Chọn thứ</option>' +
          [2,3,4,5,6,7,8].map(n => '<option value="'+n+'" '+(Number(r.weekday)===n?'selected':'')+'>'+(n===8?'Chủ nhật':'Thứ '+n)+'</option>').join('')+'</select>' : ''}
          <input class="input" type="date" data-ex-field="date" value="${esc(r.date)}" aria-label="Ngày" />
          ${r.needsConfirmation ? '<div class="small pill-danger" role="status">Cần xác nhận ngày và giờ trước khi lưu.</div>' : ''}
        </td>
        <td><input class="input" type="time" data-ex-field="start_time" value="${esc(r.start_time)}" aria-label="Giờ bắt đầu hoặc hạn" /></td>
        <td><input class="input" type="${r.kind === 'class' ? 'time' : 'number'}" data-ex-field="end_or_mins" value="${esc(r.end_or_mins)}" aria-label="Kết thúc hoặc phút" placeholder="Phút" /></td>
        <td><input class="input" data-ex-field="room" value="${esc(r.room)}" placeholder="Phòng / Ghi chú" /></td>
        <td><button class="btn btn-danger btn-xs" data-ex-del="${i}" aria-label="Xóa dòng">×</button></td>
      </tr>
    `).join('');
  }

  function openTaskModal(existing = null) {
    const isEdit = Boolean(existing);
    const dlParts = existing?.deadline_utc_seconds != null ? vnParts(existing.deadline_utc_seconds) : null;
    const dlDate = dlParts ? `${dlParts.y}-${pad2(dlParts.m)}-${pad2(dlParts.d)}` : addDaysStr(vnTodayStr(), 5);
    const dlTime = dlParts ? `${pad2(dlParts.hh)}:${pad2(dlParts.mm)}` : '23:59';
    const otherTasks = (state.data?.tasks || []).filter(t => !existing || t.id !== existing.id);
    const depSet = new Set(existing?.dependencies || []);

    openModal(isEdit ? 'Chỉnh sửa nhiệm vụ' : 'Thêm nhiệm vụ mới', `
      <form id="task-modal-form">
        <input type="hidden" name="id" value="${esc(existing?.id || ('T_' + (Date.now() % 1000000)))}" />
        <div class="form-row">
          <label>Môn học</label>
          <input name="course_id" class="input" value="${esc(existing?.course_id || 'CSC10003')}" placeholder="Ví dụ: CSC10003" />
        </div>
        <div class="form-row">
          <label>Tiêu đề nhiệm vụ *</label>
          <input name="title" class="input" required value="${esc(existing?.title || '')}" placeholder="Ví dụ: Đồ án OOP — Giai đoạn 1" />
        </div>
        <div class="form-grid-2">
          <div class="form-row">
            <label>Mức ưu tiên</label>
            <select name="priority" class="input">
              <option value="High" ${existing?.priority === 'High' ? 'selected' : ''}>Cao</option>
              <option value="Mid" ${!existing || existing.priority === 'Mid' ? 'selected' : ''}>Trung bình</option>
              <option value="Low" ${existing?.priority === 'Low' ? 'selected' : ''}>Thấp</option>
            </select>
          </div>
          <div class="form-row">
            <label>Trạng thái</label>
            <select name="status" class="input">
              <option value="Todo" ${!existing || existing.status === 'Todo' ? 'selected' : ''}>Đang chờ</option>
              <option value="InProgress" ${existing?.status === 'InProgress' ? 'selected' : ''}>Đang thực hiện</option>
              <option value="Done" ${existing?.status === 'Done' ? 'selected' : ''}>Hoàn thành</option>
              <option value="Blocked" ${existing?.status === 'Blocked' ? 'selected' : ''}>Đang bị chặn</option>
            </select>
          </div>
        </div>
        <div class="form-grid-2">
          <div class="form-row">
            <label>Tổng thời lượng (phút) *</label>
            <input name="estimated_minutes" type="number" min="15" step="15" class="input" required value="${existing?.estimated_minutes ?? 120}" />
          </div>
          <div class="form-row">
            <label>Thời gian còn lại (phút)</label>
            <input name="remaining_minutes" type="number" min="0" step="15" class="input" required value="${existing?.remaining_minutes ?? 120}" />
          </div>
        </div>
        <div class="form-grid-2">
          <div class="form-row">
            <label>Ngày hạn nộp</label>
            <input name="deadline_date" type="date" class="input" value="${dlDate}" />
          </div>
          <div class="form-row">
            <label>Giờ hạn nộp</label>
            <input name="deadline_time" type="time" class="input" value="${dlTime}" />
          </div>
        </div>
        ${otherTasks.length ? `
        <div class="form-row">
          <label>Nhiệm vụ cần hoàn thành trước (tùy chọn)</label>
          <select name="dependencies_select" class="input" multiple size="${Math.min(4, otherTasks.length)}">
            ${otherTasks.map(ot => `<option value="${esc(ot.id)}" ${depSet.has(ot.id) ? 'selected' : ''}>${esc(ot.title)}</option>`).join('')}
          </select>
        </div>` : ''}
        <div class="btn-group mt-12">
          <button type="submit" class="btn btn-primary">${isEdit ? 'Lưu thay đổi' : 'Thêm nhiệm vụ'}</button>
          <button type="button" class="btn btn-outline" id="btn-cancel-modal">Hủy</button>
        </div>
      </form>
    `);

    document.getElementById('btn-cancel-modal').onclick = closeModal;
    document.getElementById('task-modal-form').onsubmit = async (ev) => {
      ev.preventDefault();
      const fd = new FormData(ev.target);
      const est = Number(fd.get('estimated_minutes'));
      const rem = Math.min(est, Number(fd.get('remaining_minutes')));
      const dlSec = fd.get('deadline_date') ? vnDateToUtcSec(fd.get('deadline_date'), fd.get('deadline_time') || '23:59') : null;
      const deps = fd.getAll('dependencies_select').map(s => String(s).trim()).filter(Boolean);
      const payload = {
        op: isEdit ? 'task_update' : 'task_create',
        task: {
          id: String(fd.get('id')).trim(),
          course_id: String(fd.get('course_id') || '').trim(),
          title: String(fd.get('title')).trim(),
          priority: fd.get('priority'),
          status: fd.get('status'),
          estimated_minutes: est,
          remaining_minutes: rem,
          deadline_utc_seconds: dlSec,
          dependencies: deps,
        },
      };
      const res = await apiPost('/api/op', payload);
      if (!res.ok) {
        toast(friendlyError(res.error, res.error_code), 'error');
        return;
      }
      closeModal();
      toast(isEdit ? 'Đã cập nhật nhiệm vụ.' : 'Đã thêm nhiệm vụ mới.', 'success');
      await loadState(true);
    };
  }

  // ==================== TAB 4: LỊCH HỌC & XUẤT ICS ====================
  function collectCalendarEvents() {
    const d = state.data || {};
    const tMap = taskTitleMap();
    const events = [];

    for (const fe of (d.schedule?.fixed_events || [])) {
      if (state.filters.has('fixed')) {
        events.push({
          kind: 'fixed', css: 'ev-fixed', id: fe.id, title: fe.title,
          start: fe.start_utc_seconds, end: fe.end_utc_seconds, raw: fe, draggable: false,
        });
      }
    }

    for (const ss of (d.schedule?.study_sessions || [])) {
      const task = tMap.get(ss.task_id);
      const { kind, css } = sessionPresentation(ss);

      if (state.filters.has(kind)) {
        events.push({
          kind, css, id: ss.id, title: task ? task.title : 'Buổi tự học',
          start: ss.start_utc_seconds, end: ss.end_utc_seconds, raw: ss,
          draggable: !ss.is_locked && ss.status === 'Planned',
        });
      }
    }

    const prop = d.pending_proposal?.proposal?.proposed_schedule;
    if (prop && state.filters.has('proposal')) {
      const confirmedIds = new Set((d.schedule?.study_sessions || []).map(s => `${s.id}:${s.start_utc_seconds}`));
      for (const ss of (prop.study_sessions || [])) {
        if (confirmedIds.has(`${ss.id}:${ss.start_utc_seconds}`)) continue;
        const task = tMap.get(ss.task_id);
        events.push({
          kind: 'proposal', css: 'ev-proposal', id: ss.id,
          title: `[Đề xuất] ${task ? task.title : 'Buổi tự học'}`,
          start: ss.start_utc_seconds, end: ss.end_utc_seconds, raw: ss, draggable: false,
        });
      }
    }

    if (state.filters.has('deadline')) {
      for (const t of (d.tasks || [])) {
        if (t.deadline_utc_seconds != null && t.status !== 'Done' && t.status !== 'Cancelled') {
          events.push({
            kind: 'deadline', css: 'ev-deadline', id: `DL-${t.id}`,
            title: `Hạn nộp: ${t.title}`,
            start: t.deadline_utc_seconds, end: t.deadline_utc_seconds, raw: t, draggable: false,
          });
        }
      }
    }
    return events;
  }

  function renderMiniCalendar() {
    if (!state.miniMonth) return;
    const { year, month } = state.miniMonth;
    document.getElementById('mini-month-label').textContent = `Tháng ${month + 1}/${year}`;
    const first = new Date(Date.UTC(year, month, 1));
    const startDow = first.getUTCDay();
    const offset = startDow === 0 ? 6 : startDow - 1;
    const daysInMonth = new Date(Date.UTC(year, month + 1, 0)).getUTCDate();
    const today = vnTodayStr();

    const dows = ['T2', 'T3', 'T4', 'T5', 'T6', 'T7', 'CN'];
    let html = dows.map(x => `<div class="mini-cal-dow">${x}</div>`).join('');
    const prevDays = new Date(Date.UTC(year, month, 0)).getUTCDate();
    for (let i = offset - 1; i >= 0; i--) {
      html += `<button class="mini-cal-day other" disabled>${prevDays - i}</button>`;
    }
    for (let day = 1; day <= daysInMonth; day++) {
      const ds = `${year}-${pad2(month + 1)}-${pad2(day)}`;
      const cls = ['mini-cal-day'];
      if (ds === today) cls.push('today');
      if (ds === state.calAnchorDate) cls.push('selected');
      html += `<button class="${cls.join(' ')}" data-mini-date="${ds}">${day}</button>`;
    }
    document.getElementById('mini-calendar-grid').innerHTML = html;
  }

  function renderProposalBanner() {
    const pp = state.data?.pending_proposal;
    const banner = document.getElementById('proposal-banner');
    if (!pp || !pp.proposal) {
      banner.classList.add('hidden');
      return;
    }
    banner.classList.remove('hidden');
    const st = pp.proposal.status || 'NeedsConfirmation';
    const sesCount = (pp.proposal.proposed_schedule?.study_sessions || []).length;
    const valid = pp.validation?.valid !== false;
    document.getElementById('proposal-summary-text').textContent =
      `Trạng thái: ${labelStatus(st)} · ${sesCount} buổi học · ${valid ? 'Không phát hiện xung đột' : 'Có xung đột cần kiểm tra'}`;
    const friendlyReasons = (pp.proposal.reasons || []).map(translateReason).filter(Boolean);
    document.getElementById('proposal-reasons').innerHTML =
      friendlyReasons.map(r => `<div>• ${esc(r)}</div>`).join('');
    document.getElementById('btn-confirm-proposal').disabled = !valid || (st !== 'Scheduled' && st !== 'PartiallyScheduled');
  }

  function renderCalendar() {
    if (!state.data) return;
    renderMiniCalendar();
    renderProposalBanner();

    document.querySelectorAll('.seg-btn').forEach(b => b.classList.toggle('active', b.dataset.calView === state.calView));
    const events = collectCalendarEvents();
    const vp = document.getElementById('calendar-viewport');
    const today = vnTodayStr();
    const nowParts = vnParts(Math.floor(Date.now() / 1000));

    if (state.calView === 'month') {
      const [y, m] = state.calAnchorDate.split('-').map(Number);
      document.getElementById('cal-range-label').textContent = `Tháng ${m}/${y}`;
      const first = new Date(Date.UTC(y, m - 1, 1));
      const offset = first.getUTCDay() === 0 ? 6 : first.getUTCDay() - 1;
      const startDate = addDaysStr(`${y}-${pad2(m)}-01`, -offset);
      const dows = ['Thứ 2', 'Thứ 3', 'Thứ 4', 'Thứ 5', 'Thứ 6', 'Thứ 7', 'Chủ nhật'];

      let html = `<div class="month-grid">${dows.map(x => `<div class="timegrid-head-cell" style="background:var(--bg)">${x}</div>`).join('')}`;
      for (let i = 0; i < 42; i++) {
        const ds = addDaysStr(startDate, i);
        const dayEvs = events.filter(ev => {
          const p = vnParts(ev.start);
          return `${p.y}-${pad2(p.m)}-${pad2(p.d)}` === ds;
        });
        html += `<div class="month-cell ${ds === today ? 'today' : ''}" data-day-cell="${ds}">
          <div style="font-size:12px;font-weight:600;margin-bottom:4px">${ds.slice(8)}/${ds.slice(5, 7)}</div>
          ${dayEvs.slice(0, 4).map(ev => `<span class="month-ev-chip ${ev.css}" data-ev-id="${esc(ev.id)}" data-ev-kind="${ev.kind}">${fmtTimeVN(ev.start)} ${ev.raw.is_locked ? "🔒 " : ""}${esc(ev.title)}</span>`).join('')}
          ${dayEvs.length > 4 ? `<div class="muted small">+${dayEvs.length - 4} khác</div>` : ''}
        </div>`;
      }
      html += '</div>';
      vp.innerHTML = html;
      return;
    }

    const days = state.calView === 'day'
      ? [state.calAnchorDate]
      : Array.from({ length: 7 }, (_, i) => addDaysStr(getMondayStr(state.calAnchorDate), i));
    const dowLabels = ['CN', 'T2', 'T3', 'T4', 'T5', 'T6', 'T7'];

    document.getElementById('cal-range-label').textContent = state.calView === 'day'
      ? `Ngày ${fmtDateVN(days[0])}`
      : `${fmtDateVN(days[0])} – ${fmtDateVN(days[6])}`;

    const colTemplate = `58px repeat(${days.length}, minmax(0, 1fr))`;
    let headHtml = `<div class="timegrid-head" style="grid-template-columns:${colTemplate}"><div></div>`;
    for (const ds of days) {
      const [y, m, dd] = ds.split('-').map(Number);
      const dow = new Date(Date.UTC(y, m - 1, dd)).getUTCDay();
      headHtml += `<div class="timegrid-head-cell ${ds === today ? 'today' : ''}">${dowLabels[dow]} · ${pad2(dd)}/${pad2(m)}</div>`;
    }
    headHtml += '</div>';

    let axisHtml = '<div class="time-axis">';
    for (let h = HOUR_START; h < HOUR_END; h++) {
      axisHtml += `<div class="time-axis-hour">${pad2(h)}:00</div>`;
    }
    axisHtml += '</div>';

    let colsHtml = '';
    for (const ds of days) {
      const dayEvs = events.filter(ev => {
        const p = vnParts(ev.start);
        return `${p.y}-${pad2(p.m)}-${pad2(p.d)}` === ds;
      });
      const nowLine = (ds === today && nowParts.hh >= HOUR_START && nowParts.hh < HOUR_END)
        ? `<div class="now-line" style="top:${((nowParts.hh - HOUR_START) + nowParts.mm / 60) * PX_PER_HOUR}px"></div>`
        : '';

      // Deadlines are instants. Keep their markers inside the grid and separate
      // nearby markers (including 22:00 and 23:59 on the same date).
      const gridHeight = (HOUR_END - HOUR_START) * PX_PER_HOUR;
      const deadlines = dayEvs.filter(ev => ev.kind === 'deadline').sort((a, b) => a.start - b.start);
      const deadlineTops = new Map();
      const spacing = Math.min(DEADLINE_MARKER_HEIGHT + 2,
        (gridHeight - DEADLINE_MARKER_HEIGHT) / Math.max(1, deadlines.length - 1));
      let previousTop = -spacing;
      deadlines.forEach((ev, i) => {
        const p = vnParts(ev.start);
        const desired = (p.hh + p.mm / 60 - HOUR_START) * PX_PER_HOUR;
        const latest = gridHeight - DEADLINE_MARKER_HEIGHT - (deadlines.length - i - 1) * spacing;
        const top = Math.max(0, Math.min(latest, Math.max(previousTop + spacing, desired)));
        deadlineTops.set(ev.id, top);
        previousTop = top;
      });
      const blocks = dayEvs.map(ev => {
        const ps = vnParts(ev.start);
        if (ev.kind === 'deadline') {
          const hour = ps.hh + ps.mm / 60;
          const top = deadlineTops.get(ev.id);
          const edge = hour < HOUR_START ? '↑ ' : hour > HOUR_END ? '↓ ' : '';
          return `<div class="cal-event ev-deadline" style="top:${top}px;height:${DEADLINE_MARKER_HEIGHT}px"
            data-ev-id="${esc(ev.id)}" data-ev-kind="deadline" draggable="false"
            title="${esc(ev.title)} (${fmtTimeVN(ev.start)})">
            <div class="cal-event-title">${edge}${fmtTimeVN(ev.start)} · ${esc(ev.title)}</div>
          </div>`;
        }
        const pe = vnParts(ev.end);
        const startH = Math.max(HOUR_START, ps.hh + ps.mm / 60);
        const endH = Math.min(HOUR_END, Math.max(startH + 0.4, pe.hh + pe.mm / 60));
        const top = (startH - HOUR_START) * PX_PER_HOUR;
        const height = Math.max(24, (endH - startH) * PX_PER_HOUR - 2);
        return `
          <div class="cal-event ${ev.css}" style="top:${top}px;height:${height}px"
               data-ev-id="${esc(ev.id)}" data-ev-kind="${ev.kind}"
               draggable="${ev.draggable ? 'true' : 'false'}"
               title="${esc(ev.title)} (${fmtTimeVN(ev.start)}–${fmtTimeVN(ev.end)})">
            <div class="cal-event-title">${ev.raw.is_locked ? "🔒 " : ""}${esc(ev.title)}</div>
            <div class="cal-event-time">${fmtTimeVN(ev.start)}–${fmtTimeVN(ev.end)}</div>
          </div>
        `;
      }).join('');

      colsHtml += `<div class="day-col ${ds === today ? 'today' : ''}" data-day-col="${ds}">${nowLine}${blocks}</div>`;
    }

    vp.innerHTML = `<div class="timegrid-wrap">${headHtml}<div class="timegrid-body" style="grid-template-columns:${colTemplate}">${axisHtml}${colsHtml}</div></div>`;
  }

  function openFixedEventModal(defaultDate = null, defaultStart = '09:00', defaultEnd = '11:00') {
    const dateVal = defaultDate || state.calAnchorDate;
    openModal('Thêm lịch cố định', `
      <form id="fe-modal-form">
        <div class="form-row">
          <label>Tên buổi học hoặc sự kiện *</label>
          <input name="title" class="input" required placeholder="Ví dụ: Lý thuyết OOP (Phòng F203)" />
        </div>
        <div class="form-row">
          <label>Ngày *</label>
          <input name="date" type="date" class="input" required value="${dateVal}" />
        </div>
        <div class="form-grid-2">
          <div class="form-row">
            <label>Bắt đầu *</label>
            <input name="start" type="time" class="input" required value="${defaultStart}" />
          </div>
          <div class="form-row">
            <label>Kết thúc *</label>
            <input name="end" type="time" class="input" required value="${defaultEnd}" />
          </div>
        </div>
        <div class="btn-group mt-12">
          <button type="submit" class="btn btn-primary">Lưu lịch cố định</button>
          <button type="button" class="btn btn-outline" id="btn-cancel-fe">Hủy</button>
        </div>
      </form>
    `);
    document.getElementById('btn-cancel-fe').onclick = closeModal;
    document.getElementById('fe-modal-form').onsubmit = async (ev) => {
      ev.preventDefault();
      const fd = new FormData(ev.target);
      const startSec = vnDateToUtcSec(fd.get('date'), fd.get('start'));
      const endSec = vnDateToUtcSec(fd.get('date'), fd.get('end'));
      const res = await apiPost('/api/op', {
        op: 'fixed_event_create',
        fixed_event: {
          id: 'FE_' + (Date.now() % 1000000),
          title: String(fd.get('title')).trim(),
          start_utc_seconds: startSec,
          end_utc_seconds: endSec,
        },
      });
      if (!res.ok) {
        toast(friendlyError(res.error, res.error_code), 'error');
        return;
      }
      closeModal();
      toast('Đã thêm lịch cố định.', 'success');
      await loadState(true);
    };
  }

  function openEventDetailModal(evId, evKind) {
    const d = state.data;
    if (evKind === 'fixed') {
      const fe = (d.schedule?.fixed_events || []).find(x => x.id === evId);
      if (!fe) return;
      openModal('Chi tiết lịch cố định', `
        <p><strong>${esc(fe.title)}</strong></p>
        <p class="muted">Thời gian: ${fmtDateTimeVN(fe.start_utc_seconds)} – ${fmtTimeVN(fe.end_utc_seconds)}</p>
        <div class="btn-group mt-12">
          <button id="btn-del-fe" class="btn btn-danger btn-sm">Xóa sự kiện</button>
          <button id="btn-close-ev" class="btn btn-outline btn-sm">Đóng</button>
        </div>
      `);
      document.getElementById('btn-close-ev').onclick = closeModal;
      document.getElementById('btn-del-fe').onclick = async () => {
        const res = await apiPost('/api/op', { op: 'fixed_event_delete', event_id: fe.id });
        if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
        closeModal();
        toast('Đã xóa lịch cố định.', 'success');
        await loadState(true);
      };
      return;
    }

    if (evKind === 'proposal') {
      openModal('Lịch đề xuất (Chưa lưu)', `
        <p>Đây là buổi học trong bản <strong>Lịch đề xuất</strong>. Nhấn "Xác nhận &amp; Lưu lịch" trên thanh phía trên để lưu vào lịch chính của bạn.</p>
      `);
      return;
    }

    if (evKind === 'deadline') {
      const tid = evId.replace(/^DL-/, '');
      const t = (d.tasks || []).find(x => x.id === tid);
      if (!t) return;
      openModal('Hạn nộp nhiệm vụ', `
        <p><strong>${esc(t.title)}</strong>${t.course_id ? ` (${esc(t.course_id)})` : ''}</p>
        <p class="muted">Hạn nộp: ${fmtDateTimeVN(t.deadline_utc_seconds)} · Còn lại: ${t.remaining_minutes}/${t.estimated_minutes} phút</p>
      `);
      return;
    }

    const ss = (d.schedule?.study_sessions || []).find(x => x.id === evId);
    if (!ss) return;
    const t = taskTitleMap().get(ss.task_id);
    openModal('Chi tiết buổi tự học', `
      <p><strong>${esc(t ? t.title : 'Buổi tự học')}</strong></p>
      <p class="muted">Thời gian: ${fmtDateTimeVN(ss.start_utc_seconds)} – ${fmtTimeVN(ss.end_utc_seconds)}</p>
      <p class="muted">Trạng thái: <span class="pill ${sessionPresentation(ss).pill}">${esc(labelStatus(ss.status))}</span> · Khóa cố định: <strong>${ss.is_locked ? 'Đã khóa' : 'Chưa khóa'}</strong></p>
      ${ss.recovered_from_session_id ? `<p class="muted small">Đây là buổi học bù cho một buổi đã bỏ lỡ trước đó.</p>` : ''}
      <div class="btn-group mt-12">
        <button class="btn btn-primary btn-sm" data-ss-set="Completed">Hoàn thành</button>
        <button class="btn btn-outline btn-sm" data-ss-set="Missed">Đánh dấu bỏ lỡ</button>
        <button class="btn btn-outline btn-sm" data-ss-set="Planned">Đặt lại Đang chờ</button>
        <button class="btn btn-outline btn-sm" id="btn-ss-lock">${ss.is_locked ? 'Mở khóa' : 'Khóa buổi học'}</button>
      </div>
    `);
    document.querySelectorAll('[data-ss-set]').forEach(btn => {
      btn.onclick = async () => {
        const res = await apiPost('/api/op', {
          op: 'session_update_status', session_id: ss.id, status: btn.dataset.ssSet,
        });
        if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
        closeModal();
        toast(`Đã chuyển trạng thái sang "${labelStatus(btn.dataset.ssSet)}".`, 'success');
        await loadState(true);
      };
    });
    document.getElementById('btn-ss-lock').onclick = async () => {
      const res = await apiPost('/api/op', {
        op: 'session_update_status', session_id: ss.id, status: ss.status, is_locked: !ss.is_locked,
      });
      if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
      closeModal();
      toast(!ss.is_locked ? 'Đã khóa buổi học.' : 'Đã mở khóa buổi học.', 'success');
      await loadState(true);
    };
  }

  // ==================== TAB 5: PHỤC HỒI & GIẢ ĐỊNH ====================
  function renderRecoveryTab() {
    const sessions = state.data?.schedule?.study_sessions || [];
    const tMap = taskTitleMap();

    const planned = sessions.filter(s => s.status === 'Planned');
    const missed = sessions.filter(s => s.status === 'Missed');

    const selMiss = document.getElementById('sel-session-to-miss');
    selMiss.innerHTML = planned.length
      ? planned.map(s => `<option value="${esc(s.id)}">${esc(tMap.get(s.task_id)?.title || 'Buổi tự học')} (${fmtDateTimeVN(s.start_utc_seconds)}–${fmtTimeVN(s.end_utc_seconds)})</option>`).join('')
      : '<option value="">Không có buổi học nào đang chờ</option>';

    const selMissed = document.getElementById('sel-missed-session');
    selMissed.innerHTML = missed.length
      ? missed.map(s => `<option value="${esc(s.id)}">${esc(tMap.get(s.task_id)?.title || 'Buổi tự học')} (${fmtDateTimeVN(s.start_utc_seconds)}–${fmtTimeVN(s.end_utc_seconds)})</option>`).join('')
      : '<option value="">Chưa có buổi học nào bị bỏ lỡ</option>';

    const wiMiss = document.getElementById('wi-miss-session');
    wiMiss.innerHTML = '<option value="">Không giả định bỏ lỡ</option>' +
      sessions.map(s => `<option value="${esc(s.id)}">${esc(tMap.get(s.task_id)?.title || 'Buổi tự học')} (${fmtDateTimeVN(s.start_utc_seconds)})</option>`).join('');

    const box = document.getElementById('recovery-preview-box');
    const rec = state.recoveryPreview;
    if (!rec) {
      box.classList.add('hidden');
      return;
    }
    box.classList.remove('hidden');
    const status = rec.proposal?.status || 'NeedsConfirmation';
    const valid = rec.validation?.valid !== false;
    document.getElementById('recovery-metrics').innerHTML = `
      <span class="pill pill-offline">Cần bù: ${rec.missed_minutes || 0} phút</span>
      <span class="pill pill-online">Đã xếp bù: ${rec.recovered_minutes || 0} phút</span>
      <span class="pill ${valid && status === 'Scheduled' ? 'pill-primary' : 'pill-danger'}">${esc(labelStatus(status))}</span>
    `;
    const fmtList = (arr) => arr.length ? arr.map(s => `
      <div class="list-item">
        <div><strong>${esc(tMap.get(s.task_id)?.title || 'Buổi tự học')}</strong><div class="muted small">${fmtDateTimeVN(s.start_utc_seconds)}–${fmtTimeVN(s.end_utc_seconds)}</div></div>
        <span class="pill pill-neutral">${esc(labelStatus(s.status))}${s.is_locked ? ' · Đã khóa' : ''}</span>
      </div>
    `).join('') : '<div class="muted small">Chưa có buổi học.</div>';

    document.getElementById('recovery-before-list').innerHTML = fmtList(rec.before_schedule?.study_sessions || []);
    document.getElementById('recovery-after-list').innerHTML = fmtList(rec.proposal?.proposed_schedule?.study_sessions || []);
    const notes = (rec.proposal?.reasons || []).map(translateReason).filter(Boolean);
    document.getElementById('recovery-validation-note').innerHTML =
      `<strong>Kiểm tra xung đột:</strong> ${valid ? 'Hợp lệ, không phát hiện xung đột với lịch cố định và buổi đã khóa.' : 'Không đủ thời gian để hoàn thành tất cả nhiệm vụ trước hạn.'}` +
      (notes.length ? `<div class="muted">${notes.map(esc).join(' · ')}</div>` : '');
    document.getElementById('btn-commit-recovery').disabled = !valid || (status !== 'Scheduled' && status !== 'PartiallyScheduled');
  }

  // ==================== ADVANCED DRAWER (LAZY TECHNICAL DETAILS) ====================
  function renderAdvancedDrawer() {
    const d = state.data;
    if (!d) return;
    renderBenchmarkResult(d.benchmark);

    // Only render technical diagnostics when user explicitly expands "Chi tiết kỹ thuật"
    const toggle = document.getElementById('tech-details-toggle');
    const container = document.getElementById('tech-details-content');
    if (!toggle || !container) return;
    if (!toggle.open) {
      container.innerHTML = '';
      return;
    }
    const m = d.monitor || {};
    const bin = d.cpp_binary || {};
    const skillNames = (d.skills || []).map(s => s.name).join(', ') || '—';
    const toolNames = (d.tools || []).join(', ') || '—';
    const trajText = (m.events && m.events.length)
      ? JSON.stringify(m.events, null, 2)
      : 'Chưa có lượt chạy trợ lý trong phiên này.';
    container.innerHTML = `
      <div class="kv-grid">
        <div><span class="muted">Chế độ:</span> <strong>${esc(BACKEND_LABELS[m.backend] || m.backend || '—')}</strong></div>
        <div><span class="muted">Model:</span> <strong>${esc(m.model || '—')}</strong></div>
        <div><span class="muted">Tool Mode:</span> <strong>${esc(m.tool_calling_mode || '—')}</strong></div>
        <div><span class="muted">Trạng thái dừng:</span> <strong>${esc(m.stop_reason || 'idle')}</strong></div>
        <div><span class="muted">Số bước / Công cụ:</span> <strong>${m.steps ?? 0} / ${m.tool_calls ?? 0}</strong></div>
        <div><span class="muted">Độ trễ:</span> <strong>${m.latency_ms ?? 0} ms</strong></div>
        <div><span class="muted">Engine:</span> <strong>${esc(bin.name || 'ai_agent.exe')}</strong></div>
        <div><span class="muted">Phiên bản build:</span> <strong>${esc(bin.sha256_short || '—')}</strong></div>
      </div>
      <div class="small muted mt-12"><strong>Skills (${(d.skills || []).length}):</strong> ${esc(skillNames)}</div>
      <div class="small muted mt-8"><strong>Tools (${(d.tools || []).length}):</strong> ${esc(toolNames)}</div>
      <div class="subhead mt-12">Nhật ký hoạt động (đã ẩn thông tin nhạy cảm)</div>
      <pre class="code-box">${esc(trajText)}</pre>
    `;
  }

  function renderBenchmarkResult(b) {
    const sumEl = document.getElementById('benchmark-summary');
    const tblEl = document.getElementById('benchmark-table-wrap');
    if (!b) return;
    const tasks = b.results || b.tasks || [];
    const passed = b.passed_tasks ?? b.passed ?? tasks.filter(t => t.passed).length;
    const total = b.total_tasks ?? tasks.length;
    const rate = total ? ((passed / total) * 100).toFixed(1) : '0.0';
    const modeLabel = b.mode === 'ollama' ? 'Trực tuyến' : 'Ngoại tuyến';
    sumEl.innerHTML = `<strong>Chế độ:</strong> ${modeLabel} · <strong>Đạt:</strong> ${passed}/${total} (${rate}%) · <strong>Thời gian TB:</strong> ${b.average_latency_ms ?? 0} ms`;
    tblEl.innerHTML = `
      <table class="data-table compact-table">
        <thead><tr><th>Bài kiểm tra</th><th>Mức độ</th><th>Kết quả</th><th>Số bước</th><th>Thời gian</th></tr></thead>
        <tbody>
          ${tasks.map(t => `
            <tr>
              <td><strong>${esc(t.task_id || t.id)}</strong></td>
              <td>${esc(t.difficulty === 'easy' ? 'Cơ bản' : t.difficulty === 'medium' ? 'Trung bình' : t.difficulty === 'hard' ? 'Nâng cao' : '—')}</td>
              <td><span class="pill ${t.passed ? 'pill-online' : 'pill-danger'}">${t.passed ? 'Đạt' : 'Chưa đạt'}</span></td>
              <td>${t.steps ?? '—'}</td>
              <td>${t.duration_ms ?? 0} ms</td>
            </tr>
          `).join('')}
        </tbody>
      </table>
    `;
  }

  // ==================== ACTIONS & EVENT BINDINGS ====================
  async function commitPendingProposal(sourceObj = null) {
    const pp = sourceObj || state.data?.pending_proposal;
    if (!pp || !pp.proposal?.proposed_schedule) {
      return toast('Không có lịch đề xuất nào để xác nhận.', 'error');
    }
    const res = await apiPost('/api/op', {
      op: 'schedule_commit',
      user_confirmed: true,
      proposed_schedule: pp.proposal.proposed_schedule,
      study_window: pp.study_window || state.data?.study_window,
      recovery_links: pp.recovery_links || {},
    });
    if (!res.ok) {
      toast(friendlyError(res.error, res.error_code), 'error');
      return;
    }
    state.recoveryPreview = null;
    toast('Đã xác nhận và lưu lịch học thành công!', 'success');
    await loadState(true);
  }

  function readStudyWindowFromSidebar() {
    const start_minutes = timeInputToMins(document.getElementById('inp-win-start').value, 480);
    const end_minutes = timeInputToMins(document.getElementById('inp-win-end').value, 1320);
    const maxRaw = document.getElementById('inp-max-daily').value.trim();
    return {
      start_minutes,
      end_minutes,
      utc_offset_minutes: 420,
      max_daily_study_minutes: maxRaw ? Number(maxRaw) : null,
    };
  }

  function bindEvents() {
    document.querySelectorAll('.nav-tab').forEach(btn => {
      btn.addEventListener('click', () => switchTab(btn.dataset.tab));
    });
    document.querySelectorAll('[data-goto-tab]').forEach(btn => {
      btn.addEventListener('click', () => switchTab(btn.dataset.gotoTab));
    });

    const toggleCopilotBtn = document.getElementById('btn-toggle-copilot');
    if (toggleCopilotBtn) {
      toggleCopilotBtn.onclick = () => {
        const shell = document.getElementById('app-shell');
        const isNarrow = window.innerWidth <= 1280;
        const currentlyOpen = isNarrow
          ? shell.classList.contains('copilot-open')
          : !shell.classList.contains('copilot-collapsed');
        setCopilotOpen(!currentlyOpen);
      };
    }
    const closeCopilotBtn = document.getElementById('btn-close-copilot');
    if (closeCopilotBtn) closeCopilotBtn.onclick = () => setCopilotOpen(false);
    const copilotBackdrop = document.getElementById('copilot-backdrop');
    if (copilotBackdrop) copilotBackdrop.onclick = () => setCopilotOpen(false);

    const toggleSidebarBtn = document.getElementById('btn-toggle-sidebar');
    if (toggleSidebarBtn) {
      toggleSidebarBtn.onclick = () => {
        const shell = document.getElementById('app-shell');
        const open = !shell.classList.contains('sidebar-open');
        shell.classList.toggle('sidebar-open', open);
        document.getElementById('sidebar-backdrop')?.classList.toggle('hidden', !open);
      };
    }
    const sidebarBackdrop = document.getElementById('sidebar-backdrop');
    if (sidebarBackdrop) sidebarBackdrop.onclick = closeMobileSidebar;

    document.getElementById('modal-close').onclick = closeModal;
    document.getElementById('modal-backdrop').onclick = closeModal;
    document.getElementById('btn-open-advanced').onclick = () => {
      document.getElementById('advanced-drawer').classList.remove('hidden');
      renderAdvancedDrawer();
    };
    document.getElementById('btn-close-advanced').onclick = () => document.getElementById('advanced-drawer').classList.add('hidden');
    document.getElementById('drawer-backdrop').onclick = () => document.getElementById('advanced-drawer').classList.add('hidden');
    document.getElementById('tech-details-toggle').addEventListener('toggle', renderAdvancedDrawer);

    // Tab 1: Overview Checklist & Quick Add Actions
    const topbarAddBtn = document.getElementById('btn-topbar-add-task');
    if (topbarAddBtn) topbarAddBtn.onclick = () => openTaskModal(null);
    const checklistAddBtn = document.getElementById('btn-checklist-add');
    if (checklistAddBtn) checklistAddBtn.onclick = () => openTaskModal(null);

    const checklistEl = document.getElementById('overview-checklist');
    if (checklistEl) {
      checklistEl.addEventListener('change', async (ev) => {
        const cb = ev.target.closest('input[data-check-task]');
        if (!cb) return;
        const taskId = cb.dataset.checkTask;
        const t = (state.data?.tasks || []).find(x => x.id === taskId);
        if (!t) return;
        const row = cb.closest('.check-row');
        const nextChecked = cb.checked;
        const nextStatus = nextChecked ? 'Done' : 'Todo';
        const nextRemaining = nextStatus === 'Done'
          ? 0
          : (t.remaining_minutes > 0 ? t.remaining_minutes : t.estimated_minutes);
        cb.disabled = true;
        row?.classList.add('is-busy');
        const res = await apiPost('/api/op', {
          op: 'task_update',
          task: { ...t, status: nextStatus, remaining_minutes: nextRemaining },
        });
        if (!res.ok) {
          cb.checked = !nextChecked;
          cb.disabled = false;
          row?.classList.remove('is-busy');
          toast(friendlyError(res.error, res.error_code), 'error');
          return;
        }
        toast(nextStatus === 'Done' ? 'Đã hoàn thành nhiệm vụ.' : 'Đã mở lại nhiệm vụ.', 'success');
        await loadState(true);
      });

      checklistEl.addEventListener('click', (ev) => {
        const openEl = ev.target.closest('[data-open-task]');
        if (!openEl) return;
        const t = (state.data?.tasks || []).find(x => x.id === openEl.dataset.openTask);
        if (t) openTaskModal(t);
      });
    }

    const overviewSessionsEl = document.getElementById('overview-sessions');
    if (overviewSessionsEl) {
      overviewSessionsEl.addEventListener('click', (ev) => {
        const btn = ev.target.closest('[data-goto-tab]');
        if (btn) switchTab(btn.dataset.gotoTab);
      });
    }

    // Tab 1: Assistant Mode & Datasets
    document.getElementById('sel-backend').onchange = async (ev) => {
      const val = ev.target.value;
      const res = await apiPost('/api/config/backend', { backend: val, save_env: false });
      if (!res.ok) toast(friendlyError(res.error, res.error_code), 'error');
      else toast(`Đã chuyển sang "${BACKEND_LABELS[val] || val}".`, 'success');
      await loadState(true);
    };

    document.getElementById('btn-probe').onclick = async () => {
      toast('Đang kiểm tra kết nối trợ lý AI...');
      const res = await apiPost('/api/probe');
      await loadState(true);
      if (res.probe?.reachable) toast('Trợ lý AI đã kết nối thành công!', 'success');
      else toast(friendlyError(res.probe?.error || res.probe?.message, res.probe?.error_code), 'info');
    };

    document.getElementById('btn-refresh').onclick = () => loadState(false).then(() => toast('Đã làm mới dữ liệu.'));

    document.getElementById('btn-open-conn-modal').onclick = () => {
      const cfg = state.data?.backend_config || {};
      openModal('Cấu hình kết nối trợ lý AI', `
        <form id="conn-modal-form">
          <div class="form-row">
            <label>Chế độ trợ lý</label>
            <select name="backend" class="input">
              <option value="offline" ${cfg.backend === 'offline' ? 'selected' : ''}>Chế độ ngoại tuyến</option>
              <option value="local_ollama" ${cfg.backend === 'local_ollama' ? 'selected' : ''}>Trợ lý trên máy</option>
              <option value="kaggle_remote" ${cfg.backend === 'kaggle_remote' ? 'selected' : ''}>Qwen4 — Colab / Remote</option>
            </select>
          </div>
          <div class="form-row">
            <label>Địa chỉ máy chủ trực tuyến (HTTPS) ${cfg.has_kaggle_url ? '(đã lưu — để trống nếu giữ nguyên)' : ''}</label>
            <input name="kaggle_url" class="input" value="" placeholder="${cfg.has_kaggle_url ? '•••••••• (đã cấu hình)' : 'Nhập địa chỉ https://...'}" />
          </div>
          <div class="form-grid-2">
            <div class="form-row">
              <label>Tên đăng nhập</label>
              <input name="kaggle_username" class="input" value="${esc(cfg.kaggle_username || 'eduschedule')}" />
            </div>
            <div class="form-row">
              <label>Mật khẩu ${cfg.has_password ? '(đã lưu — để trống nếu giữ nguyên)' : ''}</label>
              <input name="kaggle_password" type="password" class="input" placeholder="••••••••" />
            </div>
          </div>
          <div class="form-row">
            <label>Tên mô hình trực tuyến</label>
            <input name="kaggle_model" class="input" value="${esc(cfg.kaggle_model || 'qwen4-35b-a3b')}" />
          </div>
          <div class="form-grid-2">
            <div class="form-row">
              <label>Địa chỉ trợ lý trên máy</label>
              <input name="local_url" class="input" value="${esc(cfg.local_url || 'http://127.0.0.1:11434')}" />
            </div>
            <div class="form-row">
              <label>Mô hình trên máy</label>
              <input name="local_model" class="input" value="${esc(cfg.local_model || 'qwen2.5:7b')}" />
            </div>
          </div>
          <div class="btn-group mt-12">
            <button type="submit" class="btn btn-primary">Lưu &amp; Kiểm tra kết nối</button>
            <button type="button" class="btn btn-outline" id="btn-cancel-conn">Hủy</button>
          </div>
        </form>
      `);
      document.getElementById('btn-cancel-conn').onclick = closeModal;
      document.getElementById('conn-modal-form').onsubmit = async (ev) => {
        ev.preventDefault();
        const fd = new FormData(ev.target);
        const body = Object.fromEntries(fd.entries());
        body.save_env = true;
        const res = await apiPost('/api/config/backend', body);
        if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
        closeModal();
        toast('Đã lưu cấu hình kết nối.', 'success');
        await loadState(true);
      };
    };

    document.querySelectorAll('.dataset-btn').forEach(btn => {
      btn.onclick = async () => {
        state.recoveryPreview = null;
        state.draggingSession = null;
        const res = await apiPost('/api/dataset', { dataset: btn.dataset.dataset, reseed: false });
        if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
        state.data = res;
        syncStudyWindowInputs(res.study_window);
        renderHeader(); renderOverview(); renderChat(); renderTasks(); renderCalendar(); renderRecoveryTab(); renderAdvancedDrawer();
        toast(`Đang dùng bộ dữ liệu: ${btn.textContent}`, 'success');
      };
    });

    document.getElementById('btn-reseed-demo').onclick = async () => {
      const ds = state.data?.dataset;
      if (!ds || ds === 'primary') return;
      const res = await apiPost('/api/dataset', { dataset: ds, reseed: true });
      if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
      state.data = res;
      state.draggingSession = null;
      state.recoveryPreview = null;
      syncStudyWindowInputs(res.study_window);
      renderHeader(); renderOverview(); renderChat(); renderTasks(); renderCalendar(); renderRecoveryTab(); renderAdvancedDrawer();
      toast('Đã khôi phục dữ liệu mẫu.', 'success');
    };

    // Tab 2: Chat
    document.querySelectorAll('.chip[data-prompt]').forEach(ch => {
      ch.onclick = () => {
        document.getElementById('chat-input').value = ch.dataset.prompt;
        document.getElementById('chat-input').focus();
      };
    });

    document.getElementById('btn-clear-chat').onclick = async () => {
      await apiPost('/api/chat/clear');
      await loadState(true);
    };

    const attachChatFile = async (file) => {
      if (!file) return;
      if (file.type.startsWith('image/') && !state.data?.probe?.supports_vision) {
        return toast('Hãy nhấn Kiểm tra kết nối với model hỗ trợ ảnh trước.', 'error');
      }
      const b64 = await fileToBase64(file);
      const res = await apiPost('/api/upload', { filename: file.name, content_base64: b64, extract: false });
      if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
      state.chatAttachment = { name: file.name, kind: res.kind, text: res.text || '', uploaded_path: res.uploaded_path };
      const pv = document.getElementById('chat-upload-preview');
      pv.classList.remove('hidden');
      pv.innerHTML = `Đã đính kèm: <strong>${esc(file.name)}</strong> <button class="btn btn-ghost btn-xs" id="btn-rm-att">Gỡ</button>`;
      document.getElementById('btn-rm-att').onclick = () => { state.chatAttachment = null; pv.classList.add('hidden'); };
    };
    document.getElementById('chat-file-input').onchange = ev => {
      const file = ev.target.files[0];
      ev.target.value = '';
      return attachChatFile(file);
    };
    document.getElementById('chat-input').addEventListener('paste', ev => {
      const image = Array.from(ev.clipboardData?.items || []).find(it => it.type.startsWith('image/'));
      if (image) {
        ev.preventDefault();
        attachChatFile(image.getAsFile());
      }
    });

    document.getElementById('chat-input').addEventListener('keydown', (ev) => {
      if (ev.key === 'Enter' && !ev.shiftKey) {
        ev.preventDefault();
        document.getElementById('chat-form').requestSubmit();
      }
    });

    document.getElementById('chat-form').onsubmit = async (ev) => {
      ev.preventDefault();
      const inp = document.getElementById('chat-input');
      const webSearch = ev.submitter?.id === 'btn-web-search';
      const image_path = state.chatAttachment?.kind === 'image' ? state.chatAttachment.uploaded_path : undefined;
      if (image_path && webSearch) return toast('Hãy gỡ ảnh trước khi tìm trên web.', 'error');
      let goal = inp.value.trim() || (image_path ? 'Mô tả nội dung ảnh này.' : '');
      if (webSearch && !goal) goal = 'Binary search algorithm';
      if (!goal && state.chatAttachment?.text) goal = `Phân tích nội dung tệp ${state.chatAttachment.name}`;
      if (!goal) return;
      if (!webSearch && state.chatAttachment?.kind === 'text' && state.chatAttachment.text) {
        goal += `\n\n[Nội dung tệp ${state.chatAttachment.name}]:\n${state.chatAttachment.text.slice(0, 2500)}`;
      }
      const sendBtn = document.getElementById('btn-send-chat');
      const searchBtn = document.getElementById('btn-web-search');
      sendBtn.disabled = true;
      searchBtn.disabled = true;
      sendBtn.textContent = 'Đang xử lý...';
      inp.value = '';
      state.chatAttachment = null;
      document.getElementById('chat-upload-preview').classList.add('hidden');

      try {
        const reply = await apiPost('/api/chat', { goal, max_steps: 8, search_web: webSearch, image_path });
        if (!reply.ok) toast(friendlyError(reply.error, reply.error_code), 'error');
      } finally {
        sendBtn.disabled = false;
        searchBtn.disabled = false;
        sendBtn.textContent = 'Gửi';
        await loadState(true);
      }
    };

    document.getElementById('chat-messages').onclick = async (ev) => {
      const cp = ev.target.closest('[data-copy-msg]');
      if (cp) {
        const msg = state.data?.chat_history?.[Number(cp.dataset.copyMsg)];
        if (msg) {
          navigator.clipboard?.writeText(msg.content || '').catch(() => {});
          toast('Đã sao chép nội dung trả lời.');
        }
        return;
      }
      const act = ev.target.closest('[data-chat-action]');
      if (!act) return;
      if (act.dataset.chatAction === 'view-cal') switchTab('calendar');
      else if (act.dataset.chatAction === 'confirm-prop') await commitPendingProposal();
      else if (act.dataset.chatAction === 'reject-prop') {
        await apiPost('/api/proposal/reject');
        toast('Đã từ chối lịch đề xuất.');
        await loadState(true);
      } else if (act.dataset.chatAction === 'retry-probe') {
        toast('Đang kiểm tra kết nối trợ lý AI...');
        const res = await apiPost('/api/probe');
        await loadState(true);
        if (res.probe?.reachable) toast('Trợ lý AI đã kết nối thành công!', 'success');
        else toast(friendlyError(res.probe?.error || res.probe?.message, res.probe?.error_code), 'info');
      }
    };

    // Tab 3: Tasks & Extraction
    document.getElementById('btn-new-task').onclick = () => openTaskModal(null);
    document.getElementById('task-search').oninput = renderTasks;
    document.getElementById('task-filter-status').onchange = renderTasks;
    document.getElementById('task-filter-priority').onchange = renderTasks;

    document.getElementById('tasks-tbody').onclick = async (ev) => {
      const editBtn = ev.target.closest('[data-task-edit]');
      if (editBtn) {
        const t = (state.data?.tasks || []).find(x => x.id === editBtn.dataset.taskEdit);
        if (t) openTaskModal(t);
        return;
      }
      const doneBtn = ev.target.closest('[data-task-done]');
      if (doneBtn) {
        const t = (state.data?.tasks || []).find(x => x.id === doneBtn.dataset.taskDone);
        if (!t) return;
        const nextStatus = t.status === 'Done' ? 'Todo' : 'Done';
        const res = await apiPost('/api/op', {
          op: 'task_update',
          task: { ...t, status: nextStatus, remaining_minutes: nextStatus === 'Done' ? 0 : t.estimated_minutes },
        });
        if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
        await loadState(true);
        return;
      }
      const delBtn = ev.target.closest('[data-task-del]');
      if (delBtn) {
        const res = await apiPost('/api/op', { op: 'task_delete', task_id: delBtn.dataset.taskDel });
        if (res.error_code === 'TASK_IN_USE') {
          return toast(`Hãy gỡ phụ thuộc trước khi xóa. Nhiệm vụ đang phụ thuộc: ${res.dependents.join(', ')}.`, 'error');
        }
        if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
        toast('Đã xóa nhiệm vụ.', 'success');
        await loadState(true);
      }
    };

    document.getElementById('btn-add-extract-row').onclick = () => {
      state.extractRows.push({
        kind: 'assignment', course: 'CSC10003', title: '',
        date: addDaysStr(vnTodayStr(), 5), start_time: '17:00', end_or_mins: '90', room: '',
      });
      renderExtractTable();
    };

    document.getElementById('extract-tbody').oninput = (ev) => {
      const tr = ev.target.closest('tr[data-ex-idx]');
      if (!tr) return;
      const idx = Number(tr.dataset.exIdx);
      const field = ev.target.dataset.exField;
      const row = state.extractRows[idx];
      if (!row || !field) return;
      resetConfirmation();
      if (field === 'kind' && (row.kind === 'class') !== (ev.target.value === 'class')) {
        row.end_or_mins = '';
        row.weekday = '';
      }
      row[field] = ev.target.value;
      row.error = '';
      tr.querySelector('.review-error').textContent = '';
      if (field === 'kind') renderExtractTable();
    };
    document.getElementById('apply-week').onclick = () => {
      const date = document.getElementById('review-week').value;
      if (!date) return toast('Hãy chọn tuần học trước.', 'error');
      for (const r of state.extractRows) {
        if (r.kind === 'class' && r.weekday && !r.date) r.date = addDaysStr(getMondayStr(date), Number(r.weekday)-2);
      }
      resetConfirmation();
      renderExtractTable();
    };
    document.getElementById('extract-tbody').onclick = (ev) => {
      const del = ev.target.closest('[data-ex-del]');
      if (!del) return;
      resetConfirmation();
      state.extractRows.splice(Number(del.dataset.exDel), 1);
      renderExtractTable();
    };

    const appendExtractedItems = (items) => {
      resetConfirmation();
      for (const it of (items || [])) {
        const needsConfirmation = it.needs_confirmation || it.deadline_utc_seconds == null;
        let date = needsConfirmation ? (it.local_date || '') : '';
        let st = needsConfirmation ? (it.local_time || '') : '';
        if (!needsConfirmation) {
          const p = vnParts(it.deadline_utc_seconds);
          date = `${p.y}-${pad2(p.m)}-${pad2(p.d)}`;
          st = `${pad2(p.hh)}:${pad2(p.mm)}`;
        }
        const lesson = it.kind === 'class' ? visionDetails(it) : null;
        state.extractRows.push({
          weekday: lesson?.weekday || '',
          kind: it.kind || 'assignment',
          course: it.course || '',
          title: it.title || it.evidence || '',
          date,
          start_time: lesson?.start || st,
          needsConfirmation,
          end_or_mins: lesson ? lesson.end : '90',
          room: it.location || '',
        });
      }
      renderExtractTable();
    };

    document.getElementById('btn-extract-text').onclick = async () => {
      const text = document.getElementById('extract-text-input').value.trim();
      if (!text) return toast('Hãy nhập nội dung cần trích xuất.', 'error');
      const res = await apiPost('/api/op', { op: 'extract_text', text });
      if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
      appendExtractedItems(res.items);
      toast(`Đã trích xuất ${res.items?.length || 0} mục — hãy kiểm tra lại trước khi lưu.`, 'success');
    };

    const handleExtractFile = async (file, sourceLabel = 'tệp') => {
      if (!file) return;
      const filename = file.name || `clipboard_${Date.now()}.png`;
      const isImg = /\.(png|jpe?g)$/i.test(filename) || (file.type || '').startsWith('image/');
      const uploadName = isImg && !/\.(png|jpe?g)$/i.test(filename)
        ? `clipboard_${Date.now()}.${(file.type || '').includes('jpeg') ? 'jpg' : 'png'}`
        : filename;
      const b64 = await fileToBase64(file);
      const prev = document.getElementById('extract-image-preview');
      if (isImg) {
        prev.classList.remove('hidden');
        prev.innerHTML = `<div class="muted small">Ảnh từ ${esc(sourceLabel)}: <strong>${esc(uploadName)}</strong> — đang trích xuất qua Vision...</div><img src="data:${file.type || 'image/png'};base64,${b64}" alt="Xem trước ảnh thời khóa biểu" />`;
      } else {
        prev.classList.add('hidden');
      }
      const res = await apiPost('/api/upload', { filename: uploadName, content_base64: b64, extract: true });
      if (!res.ok) {
        if (isImg) {
          prev.innerHTML = `<div class="small" style="color:var(--red)">Lỗi trích xuất ảnh (${esc(uploadName)}): ${esc(friendlyError(res.error, res.error_code))}</div><img src="data:${file.type || 'image/png'};base64,${b64}" alt="Xem trước ảnh thời khóa biểu" />`;
        }
        return toast(friendlyError(res.error, res.error_code), 'error');
      }
      if (isImg) {
        const modelTag = res.model ? ` (${res.model})` : '';
        prev.innerHTML = `<div class="muted small">Đã trích xuất ${res.items?.length || 0} mục từ ${esc(uploadName)}${esc(modelTag)} — hãy kiểm tra bảng bên dưới trước khi lưu.</div><img src="data:${file.type || 'image/png'};base64,${b64}" alt="Xem trước ảnh thời khóa biểu" />`;
      }
      appendExtractedItems(res.items);
      toast(`Đã trích xuất ${res.items?.length || 0} mục từ ${sourceLabel}.`, 'success');
    };

    document.getElementById('extract-file-input').onchange = async (ev) => {
      const file = ev.target.files?.[0];
      ev.target.value = '';
      await handleExtractFile(file, 'tệp tải lên');
    };

    document.addEventListener('paste', async (ev) => {
      if (state.tab !== 'tasks') return;
      const items = ev.clipboardData?.items || [];
      for (const it of items) {
        if (it.type && it.type.startsWith('image/')) {
          const blob = it.getAsFile();
          if (blob) {
            ev.preventDefault();
            toast('Đã nhận ảnh từ clipboard — đang gửi trích xuất...', 'info');
            await handleExtractFile(blob, 'clipboard (Ctrl+V)');
            return;
          }
        }
      }
    });

    const commit = document.getElementById('btn-commit-extract');
    commit.onclick = async () => {
      if (commit.disabled) return;
      if (!document.getElementById('chk-confirm-extract').checked)
        return toast('Hãy kiểm tra và đánh dấu xác nhận trước khi lưu.', 'error');
      if (!state.extractRows.length) return toast('Bảng duyệt đang trống.', 'error');

      const rows = [...state.extractRows];
      const requests = rows.map(r => {
        r.error = '';
        const fail = msg => { r.error = msg; return null; };
        if (!r.title.trim() || !r.date || !r.start_time) return fail('Thiếu tiêu đề, ngày hoặc giờ.');
        const start = vnDateToUtcSec(r.date, r.start_time);
        if (r.kind === 'class') {
          const course = r.course.trim();
          const note = r.room.trim();
          const title = r.title.trim() + (note ? ' (' + note + ')' : '');
          if (r.weekday && Number(r.weekday) !== weekdayOf(r.date)) return fail('Thứ không khớp ngày.');
          if (!r.end_or_mins || r.end_or_mins <= r.start_time) return fail('Giờ kết thúc phải sau giờ bắt đầu.');
          const end = vnDateToUtcSec(r.date, r.end_or_mins);
          const fullTitle = (course ? course + ' - ' : '') + title;
          return {op:'fixed_event_create', fixed_event:{
            id:'FE_'+crypto.randomUUID(), title:fullTitle, start_utc_seconds:start, end_utc_seconds:end
          }};
        }
        const mins = Number(r.end_or_mins) > 0 ? Number(r.end_or_mins) : 90;
        return {op:'task_create',task:{
          id:'EXT_'+crypto.randomUUID(), course_id:r.course.trim() || 'Chung', title:r.title.trim(),
          priority:r.kind === 'exam' ? 'High' : 'Mid', status:'Todo',
          estimated_minutes:mins, remaining_minutes:mins, deadline_utc_seconds:start, dependencies:[]
        }};
      });
      resetConfirmation();
      if (requests.includes(null)) {
        renderExtractTable();
        return toast('Chưa lưu. Hãy kiểm tra các dòng báo lỗi.', 'error');
      }
      commit.disabled = true;
      const table = document.getElementById('extract-tbody');
      table.inert = true;
      const saved = new Set();
      try {
        for (const [i, request] of requests.entries()) {
          const res = await apiPost('/api/op', request);
          if (res.ok) saved.add(rows[i]);
          else rows[i].error = friendlyError(res.error, res.error_code);
        }
      } finally {
        state.extractRows = state.extractRows.filter(r => !saved.has(r));
        table.inert = false;
        renderExtractTable();
        try { await loadState(true); } finally { commit.disabled = false; }
      }
      toast('Đã lưu ' + saved.size + '/' + rows.length + ' mục.' +
        (saved.size < rows.length ? ' Dòng chưa lưu vẫn ở bảng duyệt.' : ''),
        saved.size === rows.length ? 'success' : 'error');
    };

    // Tab 4: Calendar controls
    document.getElementById('mini-prev').onclick = () => {
      let { year, month } = state.miniMonth;
      month--;
      if (month < 0) { month = 11; year--; }
      state.miniMonth = { year, month };
      renderMiniCalendar();
    };
    document.getElementById('mini-next').onclick = () => {
      let { year, month } = state.miniMonth;
      month++;
      if (month > 11) { month = 0; year++; }
      state.miniMonth = { year, month };
      renderMiniCalendar();
    };
    document.getElementById('mini-calendar-grid').onclick = (ev) => {
      const btn = ev.target.closest('[data-mini-date]');
      if (!btn) return;
      state.calAnchorDate = btn.dataset.miniDate;
      renderCalendar();
    };

    document.querySelectorAll('.cal-filter').forEach(chk => {
      chk.onchange = () => {
        if (chk.checked) state.filters.add(chk.value);
        else state.filters.delete(chk.value);
        renderCalendar();
      };
    });

    document.getElementById('cal-today').onclick = () => {
      state.calAnchorDate = vnTodayStr();
      const [y, m] = state.calAnchorDate.split('-').map(Number);
      state.miniMonth = { year: y, month: m - 1 };
      renderCalendar();
    };
    document.getElementById('cal-prev').onclick = () => {
      const step = state.calView === 'day' ? -1 : state.calView === 'week' ? -7 : -30;
      state.calAnchorDate = addDaysStr(state.calAnchorDate, step);
      renderCalendar();
    };
    document.getElementById('cal-next').onclick = () => {
      const step = state.calView === 'day' ? 1 : state.calView === 'week' ? 7 : 30;
      state.calAnchorDate = addDaysStr(state.calAnchorDate, step);
      renderCalendar();
    };
    document.querySelectorAll('.seg-btn').forEach(btn => {
      btn.onclick = () => { state.calView = btn.dataset.calView; renderCalendar(); };
    });

    document.getElementById('btn-add-fixed-event').onclick = () => openFixedEventModal();

    document.getElementById('btn-generate-proposal').onclick = async () => {
      const s = parseStrictTime24(document.getElementById('inp-win-start').value);
      const e = parseStrictTime24(document.getElementById('inp-win-end').value);
      if (s === null || e === null) {
        return toast('Vui lòng nhập khung giờ học hợp lệ dạng 24h HH:MM (ví dụ 08:00 và 22:00).', 'error');
      }
      if (e <= s) {
        return toast(WINDOW_ORDER_ERROR, 'error');
      }
      const win = readStudyWindowFromSidebar();
      const days = Number(document.getElementById('inp-plan-days').value || 14);
      const res = await apiPost('/api/op', { op: 'schedule_preview', study_window: win, planning_days: days });
      if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
      const st = res.proposal?.status;
      if (st === 'Infeasible') {
        toast('Không đủ thời gian để hoàn thành tất cả nhiệm vụ trước hạn.', 'error');
      } else {
        toast('Đã tạo lịch đề xuất — hãy kiểm tra và bấm Xác nhận để lưu.', 'success');
      }
      await loadState(true);
    };

    document.getElementById('btn-confirm-proposal').onclick = () => commitPendingProposal();
    document.getElementById('btn-reject-proposal').onclick = async () => {
      await apiPost('/api/proposal/reject');
      toast('Đã từ chối lịch đề xuất. Lịch hiện tại của bạn được giữ nguyên.');
      await loadState(true);
    };

    document.getElementById('btn-export-ics').onclick = async () => {
      const scope = document.getElementById('sel-ics-scope').value;
      const filename = `eduschedule_${scope}.ics`;
      const res = await apiPost('/api/op', { op: 'export_ics', scope, filename });
      if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
      document.getElementById('ics-result-note').innerHTML =
        `Đã tạo tệp lịch <strong>${esc(res.filename)}</strong>. <a href="/api/files/download?filename=${encodeURIComponent(res.filename)}" download>Tải lại tệp</a>`;
      toast('Đã xuất tệp lịch (.ics) thành công.', 'success');
      const a = document.createElement('a');
      a.href = `/api/files/download?filename=${encodeURIComponent(res.filename)}`;
      a.download = res.filename;
      a.click();
    };

    // Calendar click + Drag & Drop
    const calVp = document.getElementById('calendar-viewport');
    calVp.onclick = (ev) => {
      const evEl = ev.target.closest('[data-ev-id]');
      if (evEl) {
        openEventDetailModal(evEl.dataset.evId, evEl.dataset.evKind);
        return;
      }
      const col = ev.target.closest('[data-day-col]');
      if (col) {
        const rect = col.getBoundingClientRect();
        const relY = Math.max(0, ev.clientY - rect.top);
        const h = Math.min(HOUR_END - 1, HOUR_START + Math.floor(relY / PX_PER_HOUR));
        openFixedEventModal(col.dataset.dayCol, `${pad2(h)}:00`, `${pad2(Math.min(23, h + 1))}:00`);
      }
    };

    calVp.addEventListener('dragstart', (ev) => {
      const el = ev.target.closest('.cal-event[draggable="true"]');
      if (!el) return;
      const ss = (state.data?.schedule?.study_sessions || []).find(x => x.id === el.dataset.evId);
      if (!ss || ss.is_locked || ss.status !== 'Planned') {
        ev.preventDefault();
        return;
      }
      state.draggingSession = {
        session: ss,
        dataset: state.data.dataset,
        offsetY: ev.clientY - el.getBoundingClientRect().top,
      };
      ev.dataTransfer.effectAllowed = 'move';
      ev.dataTransfer.setData('text/plain', ss.id);
    });
    calVp.addEventListener('dragend', () => { state.draggingSession = null; });
    calVp.addEventListener('dragover', (ev) => {
      if (state.draggingSession && ev.target.closest('[data-day-col]')) ev.preventDefault();
    });
    calVp.addEventListener('drop', async (ev) => {
      const col = ev.target.closest('[data-day-col]');
      if (!col || !state.draggingSession) return;
      ev.preventDefault();
      const drag = state.draggingSession;
      state.draggingSession = null;
      if (drag.dataset !== state.data?.dataset) return;
      const ss = drag.session;
      const durationSec = ss.end_utc_seconds - ss.start_utc_seconds;
      const rect = col.getBoundingClientRect();
      const relY = Math.max(0, ev.clientY - rect.top - drag.offsetY);
      const minsFromStart = Math.round(((relY / PX_PER_HOUR) * 60) / 30) * 30;
      const startMins = HOUR_START * 60 + minsFromStart;
      const newStart = vnDateToUtcSec(col.dataset.dayCol, minsToTimeInput(startMins));
      const newEnd = newStart + durationSec;
      const res = await apiPost('/api/op', {
        op: 'session_move', session_id: ss.id, start_utc_seconds: newStart, end_utc_seconds: newEnd,
      });
      if (!res.ok) {
        toast(friendlyError(res.error, res.error_code), 'error');
        return;
      }
      toast('Đã cập nhật thời gian buổi học.', 'success');
      await loadState(true);
    });

    // Tab 5: Recovery & What-If
    document.getElementById('btn-mark-missed').onclick = async () => {
      const sid = document.getElementById('sel-session-to-miss').value;
      if (!sid) return toast('Chưa có buổi học nào đang chờ.', 'error');
      const res = await apiPost('/api/op', { op: 'session_update_status', session_id: sid, status: 'Missed' });
      if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
      toast('Đã đánh dấu buổi học là Đã bỏ lỡ.', 'success');
      await loadState(true);
    };

    document.getElementById('btn-recovery-preview').onclick = async () => {
      const mid = document.getElementById('sel-missed-session').value;
      if (!mid) return toast('Chưa có buổi học bị bỏ lỡ nào để tìm lịch bù.', 'error');
      const res = await apiPost('/api/op', {
        op: 'recovery_preview', missed_session_id: mid, study_window: state.data?.study_window, planning_days: 14,
      });
      if (!res.ok) return toast(friendlyError(res.error, res.error_code), 'error');
      state.recoveryPreview = res;
      renderRecoveryTab();
      await loadState(true);
      const st = res.proposal?.status;
      if (st === 'Infeasible') toast('Không đủ thời gian để hoàn thành tất cả nhiệm vụ trước hạn.', 'error');
      else toast('Đã tạo lịch bù đề xuất.', 'success');
    };

    document.getElementById('btn-commit-recovery').onclick = () => commitPendingProposal(state.recoveryPreview);
    document.getElementById('btn-reject-recovery').onclick = async () => {
      state.recoveryPreview = null;
      await apiPost('/api/proposal/reject');
      renderRecoveryTab();
      toast('Đã từ chối phương án phục hồi.');
      await loadState(true);
    };

    document.getElementById('btn-run-whatif').onclick = async () => {
      const title = document.getElementById('wi-task-title').value.trim();
      const mins = Number(document.getElementById('wi-task-mins').value || 120);
      const days = Number(document.getElementById('wi-task-days').value || 3);
      const extraTasks = [];
      if (title) {
        extraTasks.push({
          id: 'WHATIF_TASK_1',
          course_id: 'Giả định',
          title,
          priority: 'High',
          status: 'Todo',
          estimated_minutes: mins,
          remaining_minutes: mins,
          deadline_utc_seconds: vnDateToUtcSec(addDaysStr(vnTodayStr(), days), '22:00'),
          dependencies: [],
        });
      }
      const wiStart = parseStrictTime24(document.getElementById('wi-win-start').value);
      const wiEnd = parseStrictTime24(document.getElementById('wi-win-end').value);
      const box = document.getElementById('whatif-result');
      if (wiStart === null || wiEnd === null) {
        toast('Vui lòng nhập giờ rảnh hợp lệ theo định dạng 24h HH:MM (ví dụ 18:00 và 22:00).', 'error');
        return;
      }
      if (wiEnd <= wiStart) {
        toast(WINDOW_ORDER_ERROR, 'error');
        box.innerHTML = `<div class="status-box" style="color:var(--red)">${esc(WINDOW_ORDER_ERROR)}</div>`;
        return;
      }
      const win = {
        start_minutes: wiStart,
        end_minutes: wiEnd,
        utc_offset_minutes: 420,
        max_daily_study_minutes: document.getElementById('wi-max-daily').value ? Number(document.getElementById('wi-max-daily').value) : null,
      };
      const simMissed = document.getElementById('wi-miss-session').value;
      const res = await apiPost('/api/op', {
        op: 'what_if_preview',
        extra_tasks: extraTasks,
        study_window: win,
        simulate_missed_session_id: simMissed,
        planning_days: 14,
      });
      if (!res.ok) {
        box.innerHTML = `<div class="status-box" style="color:var(--red)">${esc(friendlyError(res.error, res.error_code))}</div>`;
        return;
      }
      const p = res.proposal || {};
      const sessions = p.proposed_schedule?.study_sessions || [];
      const isOk = p.status === 'Scheduled';
      const notes = (p.reasons || []).map(translateReason).filter(Boolean);
      box.innerHTML = `
        <div class="status-box">
          <strong>Kết quả mô phỏng (Lịch chính của bạn không bị thay đổi)</strong>
          <div class="mt-8">
            Trạng thái: <span class="pill ${isOk ? 'pill-online' : 'pill-danger'}">${esc(labelStatus(p.status))}</span>
            · Số buổi học dự kiến: <strong>${sessions.length}</strong>
          </div>
          ${!isOk ? '<div class="muted small mt-8">Không đủ thời gian để hoàn thành tất cả nhiệm vụ trước hạn.</div>' : ''}
          ${notes.length ? `<div class="muted small mt-8">${notes.map(esc).join(' · ')}</div>` : ''}
        </div>
      `;
    };

    document.getElementById('btn-clear-whatif').onclick = () => {
      document.getElementById('wi-task-title').value = '';
      document.getElementById('whatif-result').innerHTML = '';
      toast('Đã hủy kết quả mô phỏng.');
    };

    // Advanced Drawer Benchmark Runner
    const runBench = async (mode) => {
      const btn = mode === 'offline' ? document.getElementById('btn-bench-offline') : document.getElementById('btn-bench-live');
      btn.disabled = true;
      document.getElementById('benchmark-summary').textContent = 'Đang chạy bộ kiểm tra đánh giá...';
      try {
        const res = await apiPost('/api/benchmark/run', { mode });
        if (!res.ok) {
          document.getElementById('benchmark-summary').innerHTML = `<span style="color:var(--red)">${esc(friendlyError(res.error, res.error_code))}</span>`;
        } else {
          renderBenchmarkResult(res.summary);
          toast('Đã hoàn tất kiểm tra đánh giá.', 'success');
        }
      } finally {
        btn.disabled = false;
      }
    };
    document.getElementById('btn-bench-offline').onclick = () => runBench('offline');
    document.getElementById('btn-bench-live').onclick = () => runBench('ollama');
  }

  function fileToBase64(file) {
    return new Promise((resolve, reject) => {
      const reader = new FileReader();
      reader.onload = () => {
        const str = String(reader.result || '');
        const idx = str.indexOf(',');
        resolve(idx >= 0 ? str.slice(idx + 1) : str);
      };
      reader.onerror = reject;
      reader.readAsDataURL(file);
    });
  }

  document.addEventListener('DOMContentLoaded', () => {
    bindEvents();
    loadState(false);
  });
})();
