"""Exercise image upload -> UI server -> C++ AgentLoop -> local Ollama fixture."""
import base64
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.request import urlopen
from urllib.error import HTTPError

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root))
from ui.server import AppRuntime, make_handler

received = []


class Model(BaseHTTPRequestHandler):
    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if self.path == "/api/show":
            reply = {"capabilities": ["completion", "vision", "tools"]}
        else:
            received.extend(body["messages"])
            reply = {"done": True, "message": {"role": "assistant",
                     "content": json.dumps({"final_answer": "F203"})}}
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(json.dumps(reply).encode())


def serve(handler):
    server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server, f"http://127.0.0.1:{server.server_port}"


def run(data):
    model, url = serve(Model)
    os.environ["EDUSCHEDULE_LOCAL_URL"] = url
    app = AppRuntime(root / "build/release/ai_agent.exe", None, data, data / ".env")
    app.backend_mode = "local_ollama"
    web, base = serve(make_handler(app))

    def post(path, **fields):
        with urlopen(base + "/api/" + path, json.dumps(fields).encode(), timeout=30) as response:
            return json.load(response)

    try:
        assert post("probe")["probe"]["supports_vision"]
        encoded = base64.b64encode((root / "assets/timetable.png").read_bytes()).decode()
        name = post("upload", filename="test.png", content_base64=encoded)["uploaded_path"]
        try:
            post("chat", goal="fixture", image_path="../" + name)
            raise AssertionError("Rejected upload reference expected")
        except HTTPError as e:
            assert e.code == 400
        response = post("chat", goal="Read room", image_path=name)
        assert any(m.get("images") == [encoded] for m in received), response
        assert response.get("answer") == "F203", response
        print("PASS image upload, path validation, C++ user image and answer")
    finally:
        for server in (web, model):
            server.shutdown()
            server.server_close()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        run(Path(directory))
