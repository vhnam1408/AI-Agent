"""HTTP mock only: run the real C++ CLI from a different working directory."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

if not __debug__:
    raise SystemExit('R06 tests require assertions: do not use -O/PYTHONOPTIMIZE')

requests = []


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        requests.append(json.loads(self.rfile.read(int(self.headers['Content-Length']))))
        data = json.dumps({'model': 'r06-http-mock', 'done': True,
                           'message': {'role': 'assistant', 'content': '{"final_answer":"ok"}'}}).encode()
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def main():
    binary = Path(sys.argv[1]).resolve()
    repo = Path(__file__).resolve().parents[2]
    server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    results = []
    try:
        with tempfile.TemporaryDirectory(prefix='r06-cli-') as work:
            cases = [('auto-skills-foreign-cwd', 'deadline', []),
                     ('no-match', 'zzq91_nomatch', []),
                     ('explicit-fixture-directory', 'r06_alpha', ['--skills-dir', str(repo / 'tests/r06/fixtures')])]
            for index, (name, goal, extra) in enumerate(cases):
                output = Path(work) / (name + '.json')
                response = subprocess.run([str(binary), '--agent', '--model', 'r06-http-mock',
                    '--url', f'http://127.0.0.1:{server.server_port}', '--goal', goal,
                    '--output', str(output), *extra], cwd=work, capture_output=True, text=True, timeout=30)
                assert response.returncode == 0, response.stderr
                data = json.loads(output.read_text(encoding='utf-8'))
                system = requests[index]['messages'][0]['content']
                assert system == data['history'][0]['content']
                assert data['status'] == 'completed' and system.startswith('You are an assistant')
                assert data['events'][-1]['terminal_status'] == 'completed'
                if index == 0:
                    assert (repo / 'skills/deadline_extraction.md').read_bytes().decode('utf-8') in system
                elif index == 1:
                    assert '[Skill:' not in system
                else:
                    assert 'R06_ALPHA_ONLY' in system and 'R06_BETA_ONLY' not in system
                results.append({'name': name, 'status': 'PASS'})
    finally:
        server.shutdown()
        server.server_close()
        thread.join()
    report = {'source': 'real_cpp_cli_with_http_mock_not_live_llm', 'results': results}
    print(json.dumps(report, indent=2))
    if len(sys.argv) > 2:
        Path(sys.argv[2]).write_text(json.dumps(report, indent=2), encoding='utf-8')


if __name__ == '__main__':
    main()
