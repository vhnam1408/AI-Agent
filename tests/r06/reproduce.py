"""Run real builds/tests; no network uploads, credential reads or model defaults."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys
import urllib.request
import urllib.parse

if not __debug__:
    raise SystemExit('Acceptance requires assertions: do not use -O/PYTHONOPTIMIZE')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--repo', type=Path, default=Path(__file__).resolve().parents[2])
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--generator')
    parser.add_argument('--compiler')
    parser.add_argument('--make-program')
    parser.add_argument('--prefix-path', help='Dependency prefix, e.g. C:/msys64/ucrt64')
    parser.add_argument('--timeout-seconds', type=int, default=900)
    parser.add_argument('--live', action='store_true')
    args = parser.parse_args()
    if args.timeout_seconds < 1:
        parser.error('--timeout-seconds must be positive')
    repo, out = args.repo.resolve(), args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)

    def run(name, command, cwd=repo, optional=False):
        with (out / (name + '.log')).open('w', encoding='utf-8') as log:
            log.write('COMMAND: ' + json.dumps([str(x) for x in command]) + '\n')
            log.flush()
            try:
                result = subprocess.run([str(x) for x in command], cwd=cwd,
                                        stdout=log, stderr=subprocess.STDOUT, check=False,
                                        timeout=args.timeout_seconds)
                code = result.returncode
            except subprocess.TimeoutExpired:
                code = 124
                log.write('\nTIMEOUT\n')
            log.write(f'\nEXIT_CODE: {code}\n')
        print(name, 'PASS' if code == 0 else 'FAIL', flush=True)
        if code and not optional:
            raise RuntimeError(f'{name} failed: see {out / (name + ".log")}')
        return code

    (out / 'runtime.json').write_text(json.dumps({
        'platform': platform.platform(), 'machine': platform.machine(),
        'cpu_count': os.cpu_count(), 'python': sys.version,
        'compiler_requested': args.compiler, 'source': str(repo),
        'execution_context': 'Kaggle' if os.environ.get('KAGGLE_KERNEL_RUN_TYPE') else 'not_verified_as_Kaggle',
    }, indent=2), encoding='utf-8')
    run('cmake-version', ['cmake', '--version'])
    run('compiler-version', [args.compiler or 'c++', '--version'])
    if shutil.which('nvidia-smi'):
        run('gpu', ['nvidia-smi'], optional=True)
    else:
        (out / 'gpu.log').write_text('NOT RUN: nvidia-smi unavailable; no GPU claim.\n')

    # Hash only relevant source inputs; never enumerate credentials, .git or output trees.
    inputs = [repo / 'CMakeLists.txt']
    for folder in ('include', 'src', 'tests', 'skills', 'config', 'assets'):
        inputs.extend(p for p in (repo / folder).rglob('*') if p.is_file()
                      and p.suffix.lower() in ('.h', '.hpp', '.cpp', '.txt', '.json', '.py', '.md'))
    manifest = {str(p.relative_to(repo)): hashlib.sha256(p.read_bytes()).hexdigest()
                for p in sorted(inputs) if p.is_file()}
    (out / 'source-sha256.json').write_text(json.dumps(manifest, indent=2), encoding='utf-8')
    if (repo / '.git').exists():  # Also accepts the .git file in a linked worktree.
        run('git-head', ['git', '-c', f'safe.directory={repo.as_posix()}', 'rev-parse', 'HEAD'])
        run('git-status', ['git', '-c', f'safe.directory={repo.as_posix()}', 'status', '--short'])
    else:
        (out / 'git-head.log').write_text('NOT RUN: snapshot has no .git; supply baseline SHA separately.\n')

    flags = ['-DCMAKE_BUILD_TYPE=Release']
    if args.generator:
        flags += ['-G', args.generator]
    if args.compiler:
        flags += [f'-DCMAKE_CXX_COMPILER={args.compiler}']
    if args.make_program:
        flags += [f'-DCMAKE_MAKE_PROGRAM={args.make_program}']
    if args.prefix_path:
        flags += [f'-DCMAKE_PREFIX_PATH={args.prefix_path}']
    root_build, r06_build = out / 'root-build', out / 'r06-build'
    root_code = run('root-configure', ['cmake', '-S', repo, '-B', root_build, '-DBUILD_TESTING=ON', *flags], optional=True)
    root_status = {'configure': 'PASS' if root_code == 0 else 'FAIL',
                   'build': 'BLOCKED', 'tests': 'BLOCKED'}
    if root_code == 0:
        root_code = run('root-build', ['cmake', '--build', root_build, '--parallel', '2'], optional=True)
        root_status['build'] = 'PASS' if root_code == 0 else 'FAIL'
        if root_code == 0:
            root_code = run('root-tests', ['ctest', '--test-dir', root_build, '--output-on-failure', '--no-tests=error'], optional=True)
            root_status['tests'] = 'PASS' if root_code == 0 else 'FAIL'
    (out / 'root-status.json').write_text(json.dumps(root_status, indent=2), encoding='utf-8')
    run('r06-configure', ['cmake', '-S', repo / 'tests/r06', '-B', r06_build, *flags])
    run('r06-build', ['cmake', '--build', r06_build, '--parallel', '2'])
    r06_code = run('r06-tests', ['ctest', '--test-dir', r06_build, '--output-on-failure', '--no-tests=error'], optional=True)
    shutil.copy2(r06_build / 'r06-results.json', out / 'r06-results.json')

    live = {'status': 'NOT RUN', 'reason': 'Live integration not requested'}
    if args.live and root_status['build'] != 'PASS':
        live = {'status': 'BLOCKED', 'reason': 'Root build unavailable; no live binary'}
    elif args.live:
        url = os.environ.get('R06_OLLAMA_URL', '')
        model = os.environ.get('R06_OLLAMA_MODEL', '')
        if not url or not model:
            live = {'status': 'BLOCKED', 'reason': 'Set agreed R06_OLLAMA_URL and R06_OLLAMA_MODEL'}
        else:
            try:
                endpoint = urllib.parse.urlsplit(url)
                if endpoint.username or endpoint.password or endpoint.query or endpoint.fragment:
                    raise ValueError('Use a backend URL without embedded secrets')
                with urllib.request.urlopen(url.rstrip('/') + '/api/tags', timeout=15) as response:
                    models = json.load(response).get('models', [])
                if model not in {m.get('name') for m in models}:
                    raise RuntimeError('Agreed model tag is unavailable; no fallback performed')
                binary = root_build / ('ai_agent.exe' if os.name == 'nt' else 'ai_agent')
                code = run('live-agent', [binary, '--agent', '--url', url, '--model', model,
                           '--goal', 'Use calculator to compute 15 + 17', '--max-steps', '6',
                           '--output', out / 'live-agent.json'], optional=True)
                data = json.loads((out / 'live-agent.json').read_text(encoding='utf-8'))
                calls = [e for e in data['events'] if (e.get('decision') or {}).get('tool_name') == 'calculator']
                ok = (code == 0 and data['status'] == 'completed' and calls
                      and any((e.get('tool_result') or {}).get('success')
                              and e['tool_result']['message'].strip() == '32' for e in calls))
                live = {'status': 'PASS' if ok else 'FAIL', 'model_requested': model,
                        'scope': 'live calculator ReAct only; does not verify R08 skill integration'}
            except Exception as error:
                # Do not serialize network exceptions: a configured URL may contain secrets.
                live = {'status': 'BLOCKED', 'reason': type(error).__name__ + ': backend/model or live artifact unavailable'}
    (out / 'live-status.json').write_text(json.dumps(live, indent=2), encoding='utf-8')
    if args.live and live['status'] == 'BLOCKED':
        return 2
    return 1 if root_code or r06_code or live['status'] == 'FAIL' else 0


if __name__ == '__main__':
    sys.exit(main())
