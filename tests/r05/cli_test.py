"""R05: chạy CLI C++ thật với HTTP mock, không thay solver/checker bằng mock."""
import base64
import copy
import json
import subprocess
import sys
import tempfile
import threading
import traceback
from datetime import datetime, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

if not __debug__:
    raise SystemExit('R05 tests require assertions: do not use -O/PYTHONOPTIMIZE')

APP = Path(sys.argv[1]).resolve()
OUTPUT = Path(sys.argv[2]).resolve()
REPO = Path(__file__).resolve().parents[2]
TEXT = 'Nộp Báo cáo OOP ngày 10/12/2026 lúc 17:00.'
NOW = int(datetime(2026, 12, 10, 1, tzinfo=timezone.utc).timestamp())
records = []
source_text = TEXT
extra_items = []
failure = False


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        records.append(request)
        if len(request['messages']) == 1:
            content = 'legacy OK'
        elif request['messages'][1]['content'].startswith('SOURCE_ID:'):
            content = json.dumps({'items': [dict(kind='submission', course='OOP', title='Báo cáo',
                date_text=source_text, location=None, evidence=source_text), *extra_items]}, ensure_ascii=False)
        else:
            previous = sum(m['role'] == 'assistant' for m in request['messages'])
            check_only = 'Do not call schedule_solver.' in request['messages'][1]['content']
            if previous == 0 and not check_only:
                content = json.dumps({'tool_name': 'schedule_solver', 'arguments': {'operation': 'preview'}})
            elif previous == 0 or previous == 1 and not check_only:
                content = json.dumps({'tool_name': 'conflict_checker', 'arguments': {}})
            else:
                # Cố tình nói sai: output chính phải vẫn dựa trên tool, không tin câu này.
                content = json.dumps({'final_answer': 'All schedules are valid, no missing work.'})
        raw = json.dumps({'error': 'R05 simulated Ollama error'} if failure else {
            'model': request['model'], 'message': {'content': content}, 'eval_count': 12}).encode()
        self.send_response(500 if failure else 200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)


def request():
    return {'source_id': 'r05-source', 'text': source_text,
        'task_details': [{'item_index': 0, 'id': 'T1', 'estimated_minutes': 180}],
        'now_utc_seconds': NOW, 'planning_end_utc_seconds': NOW + 4 * 3600,
        'current_schedule': {'fixed_events': [], 'study_sessions': []}}


results = []
server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
thread = threading.Thread(target=server.serve_forever, daemon=True)
thread.start()
try:
    with tempfile.TemporaryDirectory(prefix='r05-') as folder:
        root = Path(folder)
        counter = 0

        def run(data=None, resume=None, replies=None, cancel=False, output=None):
            global counter
            counter += 1
            result_path = output or root / f'result-{counter}.json'
            command = [str(APP), '--schedule', '--model', 'r05-mock:4b', '--url',
                f'http://127.0.0.1:{server.server_port}', '--skills-dir', str(REPO / 'skills'),
                '--output', str(result_path)]
            if resume:
                command += ['--resume', str(resume)]
            else:
                input_path = root / f'input-{counter}.json'
                input_path.write_text(json.dumps(data, ensure_ascii=False), encoding='utf-8')
                command += ['--request', str(input_path)]
            if replies is not None:
                reply_path = root / f'answers-{counter}.json'
                reply_path.write_text(json.dumps(replies), encoding='utf-8')
                command += ['--answers', str(reply_path)]
            if cancel:
                command += ['--cancel']
            completed = subprocess.run(command, cwd=root, capture_output=True, timeout=30)
            assert result_path.is_file(), completed.stderr.decode('utf-8', errors='replace')
            return json.loads(result_path.read_text(encoding='utf-8')), result_path, completed.returncode

        def tool_names(data):
            return [e['decision']['tool_name'] for e in data['events']
                    if (e.get('decision') or {}).get('tool_name')]

        def check(name, function):
            global source_text, extra_items, failure
            records.clear(); source_text = TEXT; extra_items = []; failure = False
            try:
                function()
                results.append({'id': name, 'status': 'PASS'})
            except Exception as error:
                results.append({'id': name, 'status': 'FAIL', 'error': repr(error), 'traceback': traceback.format_exc()})

        def full():
            data, _, code = run(request())
            assert code == 0 and data['status'] == 'completed'
            assert data['solver']['status'] == 'Scheduled' and data['schedule_valid']
            assert data['repository_count'] == 1 and data['tasks'][0]['estimated_minutes'] == 180
            assert tool_names(data) == ['schedule_solver', 'conflict_checker']
            assert data['confirmations'][0]['status'] == 'not_required'
            assert data['state']['answers'] == [] and data['model_requested'] == 'r05-mock:4b'
            assert data['extraction']['response_metadata']['model_used'] == 'r05-mock:4b'
            assert 'Tool command schemas:' in records[1]['messages'][1]['content']
            assert 'schedule_solver' in records[1]['messages'][0]['content']
            assert all(r['think'] is False for r in records), 'R05 must request final JSON without thinking'

        check('R05-01-03-05-06-08-text-full-schema-model', full)

        def legacy_default():
            text_file = root / 'legacy.txt'; text_file.write_text('hello', encoding='utf-8')
            done = subprocess.run([str(APP), '--model', 'legacy-mock', '--url',
                f'http://127.0.0.1:{server.server_port}', '--text', str(text_file),
                '--output', str(root / 'legacy.json')], capture_output=True, timeout=10)
            assert done.returncode == 0 and 'think' not in records[0]

        check('R05-think-option-preserves-legacy-client-default', legacy_default)

        def partial():
            req = request(); req['planning_end_utc_seconds'] = NOW + 3600
            data, _, code = run(req)
            assert code == 0 and data['solver']['status'] == 'PartiallyScheduled'
            assert data['solver']['unscheduled_tasks'][0]['missing_minutes'] == 120
            assert '120' in data['answer'] and 'All schedules' not in data['answer']

        check('R05-07-partial-grounded-reasons', partial)

        def infeasible():
            req = request(); req['planning_end_utc_seconds'] = NOW + 3600
            req['current_schedule']['fixed_events'] = [dict(id='class', title='Class',
                start_utc_seconds=NOW, end_utc_seconds=NOW + 3600)]
            data, _, code = run(req)
            assert code == 0 and data['solver']['status'] == 'Infeasible'
            assert not data['schedule_valid'] and data['solver']['unscheduled_tasks'][0]['missing_minutes'] == 180
            assert 'Infeasible' in data['answer'] and len(data['reasons']) > 0

        check('R05-07-infeasible-real-solver', infeasible)

        def conflict():
            req = request(); req['operation'] = 'check'
            req['current_schedule']['fixed_events'] = [dict(id='class', title='Class',
                start_utc_seconds=NOW + 3600, end_utc_seconds=NOW + 7200)]
            req['proposed_schedule'] = copy.deepcopy(req['current_schedule'])
            req['proposed_schedule']['study_sessions'] = [dict(id='overlap', task_id='T1',
                start_utc_seconds=NOW + 3600, end_utc_seconds=NOW + 7200)]
            data, _, code = run(req)
            assert code == 0 and not data['schedule_valid']
            assert tool_names(data) == ['conflict_checker'] and 'Conflict:' in data['answer']
            assert 'All schedules' not in data['answer']

        check('R05-06-07-conflict-real-checker', conflict)

        def ambiguous():
            global source_text
            source_text = 'Nộp Báo cáo OOP ngày 10/12 lúc 17:00.'
            first, snapshot, code = run(request())
            assert code == 3 and first['status'] == 'needs_confirmation'
            assert first['tasks'] == [] and not first['events'] and len(records) == 1
            pending = first['confirmations'][0]
            assert 'year' in pending['required_fields'] and pending['questions']
            answer = {k: pending[k] for k in ['source_id', 'item_index', 'revision']}
            answer.update(explicit_confirmation=True, when={'year': 2026})
            before = snapshot.read_bytes()
            second, _, code = run(resume=snapshot, replies={'answers': [answer]})
            assert code == 0 and second['status'] == 'completed'
            assert snapshot.read_bytes() == before and second['repository_count'] == 1
            assert second['tasks'][0]['title'] == 'Báo cáo'
            assert second['state']['source'] == first['state']['source']
            assert second['tasks'][0]['deadline_utc_seconds'] == NOW + 9 * 3600
            assert len(records) == 4, 'Resume queried extraction again'

        check('R05-04-ambiguous-confirm-resume-preserve', ambiguous)

        def invalid_and_cancel():
            global source_text
            source_text = 'Nộp Báo cáo OOP vào thứ Sáu.'
            data, snapshot, _ = run(request()); pending = data['confirmations'][0]
            answer = {k: pending[k] for k in ['source_id', 'item_index', 'revision']}
            answer.update(explicit_confirmation=True, when=dict(year=2026, month=12, day=40,
                hour=17, minute=0, utc_offset_minutes=420))
            invalid, saved, code = run(resume=snapshot, replies={'answers': [answer]})
            assert code == 3 and invalid['status'] == 'needs_confirmation' and not invalid['events']
            assert invalid['tasks'] == [] and len(records) == 1
            cancelled, _, code = run(resume=saved, cancel=True)
            assert code == 0 and cancelled['status'] == 'cancelled' and not cancelled['events']
            answer['revision'] = invalid['confirmations'][0]['revision']
            answer['when']['day'] = 11
            good, _, code = run(resume=saved, replies={'answers': [answer]})
            assert code == 0 and good['repository_count'] == 1

        check('R05-04-invalid-date-cancel-correct', invalid_and_cancel)

        def wrong_revision():
            global source_text
            source_text = 'Nộp Báo cáo OOP ngày 10/12 lúc 17:00.'
            data, snapshot, _ = run(request()); pending = data['confirmations'][0]
            answer = dict(source_id=pending['source_id'], item_index=0, revision=99,
                explicit_confirmation=True, when={'year': 2026})
            data, _, code = run(resume=snapshot, replies={'answers': [answer]})
            assert code == 3 and data['confirmation_errors'] and not data['events']
            assert data['state']['answers'] == []

        check('R05-04-stale-answer-rejected', wrong_revision)

        def missing_duration():
            req = request(); req.pop('task_details')
            data, snapshot, code = run(req)
            assert code == 3 and data['status'] == 'needs_input' and not data['events']
            data, _, code = run(resume=snapshot, replies={'task_details': request()['task_details']})
            assert code == 0 and data['repository_count'] == 1 and len(records) == 4

        check('R05-duration-not-invented', missing_duration)

        def fractional_duration():
            req = request(); req['task_details'][0]['estimated_minutes'] = 180.5
            data, _, code = run(req)
            assert code == 1 and 'so nguyen' in data['error'] and not data['events']

        check('R05-duration-must-be-integer', fractional_duration)

        def duplicate():
            global extra_items
            text = 'Nộp Bài tập OOP ngày 10/12/2026 lúc 18:00.'
            extra_items = [dict(kind='submission', course='OOP', title='Bài tập', date_text=text, location=None, evidence=text)]
            req = request(); req['text'] += '\n' + text
            req['task_details'].append(dict(item_index=1, id='T1', estimated_minutes=60))
            data, _, code = run(req)
            assert code == 1 and 'trung id' in data['error'] and not data['events']

        check('R05-duplicate-task-id-rejected', duplicate)

        def image_transport():
            req = request(); req.pop('text'); req['image'] = str(REPO / 'assets/timetable.png')
            data, _, code = run(req)
            assert code == 3 and data['status'] == 'needs_confirmation'
            assert base64.b64decode(records[0]['messages'][1]['images'][0]) == (REPO / 'assets/timetable.png').read_bytes()
            assert 'evidence' in data['confirmations'][0]['required_fields']

        check('R05-02-image-transport-only-needs-verification', image_transport)

        def invalid_image():
            req = request(); req['image'] = str(root / 'missing.png')
            data, _, code = run(req)
            assert code == 1 and 'Anh khong ton tai' in data['error'] and not records
            image = root / 'bad.png'; image.write_bytes(b'not a real image')
            req['image'] = str(image)
            data, _, code = run(req)
            assert code == 1 and 'PNG, JPEG' in data['error'] and not records

        check('R05-invalid-or-missing-image', invalid_image)

        def llm_error():
            global failure
            failure = True
            data, _, code = run(request())
            assert code == 1 and 'Extraction:' in data['error'] and data['extraction_error']
            assert not data['events']

        check('R05-Ollama-error-stops-workflow', llm_error)

        def policy():
            req = request(); req['deny_tools'] = ['schedule_solver']
            data, _, code = run(req)
            assert code == 2 and data['status'] == 'tool_error' and not data.get('schedule_valid', False)
            assert any('denied by policy' in (e.get('tool_result') or {}).get('message', '') for e in data['events'])

        check('R05-policy-not-overridden', policy)

        def no_overwrite():
            global source_text
            source_text = 'Nộp Báo cáo OOP ngày 10/12 lúc 17:00.'
            _, snapshot, _ = run(request()); before = snapshot.read_bytes()
            _, _, code = run(resume=snapshot, output=snapshot)
            assert code == 1 and snapshot.read_bytes() == before

        check('R05-resume-snapshot-not-overwritten', no_overwrite)

        def fixed_request(kind='class', date='10/12/2026 at 08:00', image=False):
            line = f'{kind} OOP on {date}.'
            extra_items.append(dict(kind=kind, course='OOP', title=kind,
                date_text=line, location=None, evidence=line))
            req = request(); req['text'] += '\n' + line
            if image:
                req.pop('text')
                req['image'] = str(REPO / 'assets/timetable.png')
            return req

        def interval(start=NOW, end=NOW + 3600):
            return dict(source_id='r05-source', item_index=1, id='F1',
                start_utc_seconds=start, end_utc_seconds=end,
                explicit_confirmation=True, evidence_verified=True)

        def assert_fixed(data, start=NOW, end=NOW + 3600, event_id='F1'):
            assert not data['committed'] and data['checker']['success']
            schedule = data['solver']['proposed_schedule']
            fixed = schedule['fixed_events']
            assert len(fixed) == 1 and fixed[0]['id'] == event_id
            assert (fixed[0]['start_utc_seconds'], fixed[0]['end_utc_seconds']) == (start, end)
            sessions = schedule['study_sessions']
            assert sessions and sum(s['end_utc_seconds'] - s['start_utc_seconds'] for s in sessions) == 180 * 60
            assert all(s['end_utc_seconds'] <= start or s['start_utc_seconds'] >= end for s in sessions)
            assert data['schedule_input']['fixed_events'] == fixed
            assert tool_names(data) == ['schedule_solver', 'conflict_checker']

        def missing_fixed_end():
            data, _, code = run(fixed_request())
            assert code == 3 and data['status'] == 'needs_input', 'class without end reached solver'
            assert not data['events'] and data['fixed_event_questions'][0]['item_index'] == 1
            assert 'end_utc_seconds' in data['fixed_event_questions'][0]['required_fields']

        check('R05-fixed-missing-end-blocks-before-solver', missing_fixed_end)

        def text_fixed():
            req = fixed_request(); req['fixed_event_details'] = [interval()]
            data, _, code = run(req)
            assert code == 0
            assert_fixed(data)

        check('R05-fixed-text-real-interval-preserved', text_fixed)

        def exam_fixed():
            req = fixed_request('exam', '10/12/2026 from 08:00 to 09:00')
            req['fixed_event_details'] = [interval()]
            data, _, code = run(req)
            assert code == 0
            assert_fixed(data)

        check('R05-fixed-exam-explicit-range', exam_fixed)

        def ambiguous_fixed_resume():
            req = fixed_request(date='next week at 08:00')
            first, snapshot, code = run(req)
            assert code == 3 and first['status'] == 'needs_confirmation' and not first['events']
            before = snapshot.read_bytes()
            data, _, code = run(resume=snapshot, replies={'fixed_event_details': [interval()]})
            assert code == 0 and snapshot.read_bytes() == before
            assert len(records) == 4, 'Resume extracted again'
            assert_fixed(data)

        check('R05-fixed-ambiguous-resume-explicit-UTC', ambiguous_fixed_resume)

        def visual_fixed_resume():
            req = fixed_request(image=True)
            first, snapshot, code = run(req)
            assert code == 3 and first['status'] == 'needs_confirmation' and not first['events']
            assert records[0]['messages'][1]['images']
            pending = first['confirmations'][0]
            answer = {k: pending[k] for k in ['source_id', 'item_index', 'revision']}
            answer.update(explicit_confirmation=True, evidence_verified=True)
            data, _, code = run(resume=snapshot,
                replies={'answers': [answer], 'fixed_event_details': [interval()]})
            assert code == 0
            assert_fixed(data)

        check('R05-fixed-image-verified-before-solver', visual_fixed_resume)

        def duplicate_fixed():
            req = fixed_request(); req['fixed_event_details'] = [interval()]
            existing = dict(id='existing', title='class', start_utc_seconds=NOW, end_utc_seconds=NOW + 3600)
            req['current_schedule']['fixed_events'] = [existing]
            data, _, code = run(req)
            assert code == 0
            assert_fixed(data, event_id='existing')
            assert data['solver']['proposed_schedule']['fixed_events'] == [existing]

        check('R05-fixed-request-duplicate-preserves-original', duplicate_fixed)

        def fixed_checker_conflict():
            req = fixed_request(); req['fixed_event_details'] = [interval()]
            req['operation'] = 'check'
            req['proposed_schedule'] = dict(fixed_events=[dict(id='F1', title='class',
                start_utc_seconds=NOW, end_utc_seconds=NOW + 3600)], study_sessions=[
                dict(id='overlap', task_id='T1', start_utc_seconds=NOW, end_utc_seconds=NOW + 1800)])
            data, _, code = run(req)
            assert code == 0 and not data['schedule_valid']
            assert 'overlaps fixed event F1' in data['checker']['message']
            assert data['schedule_input']['fixed_events'] == req['proposed_schedule']['fixed_events']

        check('R05-fixed-checker-sees-confirmed-conflict', fixed_checker_conflict)

        def fixed_invalid_details():
            req = fixed_request(); detail = interval(); detail['explicit_confirmation'] = False
            req['fixed_event_details'] = [detail]
            data, _, code = run(req)
            assert code == 3 and data['status'] == 'needs_confirmation' and not data['events']
            detail.update(explicit_confirmation=True, end_utc_seconds=NOW)
            data, _, code = run(req)
            assert code == 1 and not data['events'], 'zero length fixed event accepted'

        check('R05-fixed-no-fabricated-confirmation-or-duration', fixed_invalid_details)

        def step_event_schema():
            data, _, code = run(request())
            assert code == 0
            fields = {'step_index', 'thought', 'observation', 'decision', 'tool_result',
                'duration_ms', 'is_loop_warning', 'loop_message', 'error_message',
                'terminal_status', 'model_response'}
            assert all(fields <= e.keys() for e in data['events'])
            assert data['events'][-1]['terminal_status'] == 'completed'
            assert all(e['duration_ms'] >= 0 and 'latency_ms' in e['model_response']
                and 'total_tokens' in e['model_response'] for e in data['events'])

        check('R01-schedule-full-StepEvent-JSON', step_event_schema)
finally:
    server.shutdown(); server.server_close(); thread.join()

report = {'source': 'real_cpp_cli_real_extractor_confirmation_repository_solver_checker_http_mock',
          'passed': sum(r['status'] == 'PASS' for r in results),
          'failed': sum(r['status'] == 'FAIL' for r in results), 'results': results,
          'live_vision': 'NOT RUN: HTTP transport test does not prove image understanding'}
OUTPUT.parent.mkdir(parents=True, exist_ok=True)
OUTPUT.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding='utf-8')
print(json.dumps(report, ensure_ascii=True, indent=2))
sys.exit(bool(report['failed']))
