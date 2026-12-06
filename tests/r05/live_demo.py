"""Minh chứng R05 bằng CLI C++ và Ollama thật. Chỉ chấm sau khi đọc JSON thực tế."""
import copy
import hashlib
import json
import subprocess
import sys
import urllib.request
from datetime import datetime, timezone
from pathlib import Path

if not __debug__:
    raise SystemExit('Live acceptance requires assertions: do not use -O/PYTHONOPTIMIZE')

APP, ENDPOINT, MODEL, OUTPUT = sys.argv[1:5]
APP = Path(APP).resolve(); OUTPUT = Path(OUTPUT).resolve()
REPO = Path(__file__).resolve().parents[2]
FIXTURES = Path(__file__).resolve().parent / 'fixtures'
OUTPUT.mkdir(parents=True, exist_ok=True)
NOW = int(datetime(2026, 12, 10, 1, tzinfo=timezone.utc).timestamp())


def save(path, data):
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding='utf-8')


def run(name, request=None, resume=None, answers=None, expected='completed'):
    folder = OUTPUT / name
    folder.mkdir()  # Không ghi đè một run cũ.
    result_file = folder / 'result.json'
    command = [str(APP), '--schedule', '--model', MODEL, '--url', ENDPOINT,
               '--skills-dir', str(REPO / 'skills'), '--output', str(result_file)]
    if resume:
        command += ['--resume', str(resume)]
    else:
        save(folder / 'request.json', request)
        command += ['--request', str(folder / 'request.json')]
    if answers is not None:
        save(folder / 'answers.json', answers)
        command += ['--answers', str(folder / 'answers.json')]
    with (folder / 'application.log').open('w', encoding='utf-8') as log:
        completed = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, timeout=900)
    save(folder / 'run-status.json', {'exit_code': completed.returncode, 'model': MODEL, 'expected_status': expected})
    assert result_file.is_file(), f'{name}: missing CLI JSON; see application.log'
    data = json.loads(result_file.read_text(encoding='utf-8'))
    statuses = (expected,) if isinstance(expected, str) else expected
    assert data['status'] in statuses, f'{name}: {data.get("status")}: {data.get("error", data.get("answer"))}'
    assert completed.returncode == (0 if data['status'] == 'completed' else 3)
    print(name, data['status'], data.get('answer', ''), flush=True)
    return data, result_file


def base():
    return {'source_id': 'r05-live', 'text': (FIXTURES / 'clear.txt').read_text(encoding='utf-8').strip(),
            'task_details': [{'item_index': 0, 'id': 'LIVE1', 'estimated_minutes': 180}],
            'now_utc_seconds': NOW, 'planning_end_utc_seconds': NOW + 4 * 3600,
            'current_schedule': {'fixed_events': [], 'study_sessions': []}}


def tools(data):
    return [(e.get('decision') or {}).get('tool_name') for e in data['events'] if e.get('tool_result')]


def reply(data, visual=False):
    pending = next(c for c in data['confirmations'] if c['status'] == 'pending')
    answer = {k: pending[k] for k in ['source_id', 'item_index', 'revision']}
    # Đây là câu trả lời fixture tường minh, sau khi đã kiểm nội dung extraction.
    # CLI không tự đặt xác nhận từ output LLM; UI thực tế cần người dùng bấm xác nhận.
    answer.update(explicit_confirmation=True,
                  when={'year': 2026, 'month': 12, 'day': 10, 'hour': 17, 'minute': 0,
                        'utc_offset_minutes': 420}, evidence_verified=visual)
    return {'answers': [answer]}


try:
    clear, clear_file = run('text-clear', request=base())
    assert clear['solver']['status'] == 'Scheduled' and clear['schedule_valid']
    assert clear['confirmations'][0]['status'] == 'not_required'
    assert tools(clear) == ['schedule_solver', 'conflict_checker']
    assert clear['tasks'][0]['deadline_utc_seconds'] == NOW + 9 * 3600
    assert clear['extraction']['response_metadata']['model_used'] == MODEL

    ambiguous = base()
    ambiguous['text'] = (FIXTURES / 'ambiguous.txt').read_text(encoding='utf-8').strip()
    pending, pending_file = run('text-ambiguous', request=ambiguous, expected='needs_confirmation')
    assert not pending['events'] and not pending['tasks']
    assert pending['extraction']['items'][0]['normalized']['year'] is None
    assert any(c['questions'] for c in pending['confirmations'])
    confirmed, _ = run('text-confirmed', resume=pending_file, answers=reply(pending))
    assert confirmed['solver']['status'] == 'Scheduled' and confirmed['repository_count'] == 1
    assert confirmed['state']['source'] == pending['state']['source']

    image_request = base(); image_request.pop('text')
    image = FIXTURES / 'deadline.png'
    image_request['image'] = str(image)
    visual, visual_file = run('image-extracted', request=image_request, expected='needs_confirmation')
    expected = json.loads((FIXTURES / 'expected.json').read_text(encoding='utf-8'))
    item = visual['extraction']['items'][0]
    assert len(visual['extraction']['items']) == 1
    for key in ['kind', 'course', 'title']:
        assert item[key] == expected[key], f'Vision field {key}: {item[key]!r}'
    for key in ['year', 'month', 'day', 'hour', 'minute', 'utc_offset_minutes']:
        assert item['normalized'][key] == expected[key], f'Vision date {key}'
    assert '10/12/2026' in item['evidence'] and '17:00' in item['evidence']
    assert not visual['events'] and not visual['tasks']
    visual_done, _ = run('image-confirmed', resume=visual_file, answers=reply(visual, visual=True))
    assert visual_done['schedule_valid'] and visual_done['solver']['status'] == 'Scheduled'

    partial, _ = run('partial', resume=clear_file, answers={'planning_end_utc_seconds': NOW + 3600})
    assert partial['solver']['status'] == 'PartiallyScheduled'
    assert partial['solver']['unscheduled_tasks'][0]['missing_minutes'] == 120 and '120' in partial['answer']
    busy = {'fixed_events': [dict(id='class', title='Class', start_utc_seconds=NOW,
                                 end_utc_seconds=NOW + 3600)], 'study_sessions': []}
    infeasible, _ = run('infeasible', resume=clear_file, answers={
        'planning_end_utc_seconds': NOW + 3600, 'current_schedule': busy})
    assert infeasible['solver']['status'] == 'Infeasible' and not infeasible['schedule_valid']
    assert infeasible['solver']['unscheduled_tasks'][0]['missing_minutes'] == 180

    conflict_schedule = copy.deepcopy(busy)
    conflict_schedule['study_sessions'] = [dict(id='overlap', task_id='LIVE1',
        start_utc_seconds=NOW, end_utc_seconds=NOW + 3600)]
    conflict, _ = run('conflict', resume=clear_file, answers={
        'operation': 'check', 'current_schedule': busy, 'proposed_schedule': conflict_schedule})
    assert not conflict['schedule_valid'] and 'Conflict:' in conflict['answer']
    assert tools(conflict) == ['conflict_checker']

    fixed_request = base()
    fixed_request['text'] += '\nClass OOP on 10/12/2026 from 08:00 to 09:00.'
    fixed_pending, fixed_file = run('fixed-source', request=fixed_request,
        expected=('needs_input', 'needs_confirmation'))
    assert not fixed_pending['events']
    fixed_items = [(i, item) for i, item in enumerate(fixed_pending['extraction']['items'])
                   if item['kind'] == 'class']
    assert len(fixed_items) == 1, 'Backend omitted or invented source class'
    index, item = fixed_items[0]
    assert '08:00' in item['evidence'] and '09:00' in item['evidence']
    # Explicit test-fixture answer after checking evidence, not human confirmation.
    fixed_done, _ = run('fixed-confirmed', resume=fixed_file, answers={'fixed_event_details': [
        dict(source_id=fixed_pending['state']['source']['id'], item_index=index,
             id='LIVE_CLASS', start_utc_seconds=NOW, end_utc_seconds=NOW + 3600,
             explicit_confirmation=True, evidence_verified=True)]})
    schedule = fixed_done['solver']['proposed_schedule']
    assert len(schedule['fixed_events']) == 1
    fixed = schedule['fixed_events'][0]
    assert fixed['start_utc_seconds'] == NOW and fixed['end_utc_seconds'] == NOW + 3600
    assert fixed_done['schedule_input']['fixed_events'] == schedule['fixed_events']
    assert schedule['study_sessions'] and all(
        s['start_utc_seconds'] >= NOW + 3600 for s in schedule['study_sessions'])
    assert fixed_done['checker']['success'] and not fixed_done['committed']

    with urllib.request.urlopen(ENDPOINT + '/api/ps', timeout=10) as response:
        running = json.load(response)['models']
    gpu = next(m for m in running if m['name'] == MODEL)
    assert gpu.get('size_vram', 0) > 0, 'No measured GPU allocation for R05 model'
    save(OUTPUT / 'r05-live-acceptance.json', {
        'source': 'real_cpp_cli_real_ollama_real_domain_tools', 'model': MODEL,
        'criteria': {f'R05-{i:02}': 'PASS' for i in range(1, 9)},
        'image_sha256': hashlib.sha256(image.read_bytes()).hexdigest(),
        'image_expected_fields_checked': list(expected.keys())[1:],
        'confirmation': 'explicit fixture answer after verifying extraction; not automatic LLM approval',
        'size_vram': gpu['size_vram'], 'calculator_regression': 'see R06 artifacts',
        'business_results': ['Scheduled', 'PartiallyScheduled', 'Infeasible', 'Conflict'],
        'extracted_fixed_event_interval_preserved': True,
        'snapshots_preserved': True})
    print('R05: 8/8 live acceptance criteria PASS', flush=True)
except Exception as error:
    save(OUTPUT / 'live-error.json', {'error': repr(error), 'model': MODEL})
    raise
