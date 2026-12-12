
import time
import json
from http.server import BaseHTTPRequestHandler, HTTPServer


HOST = "127.0.0.1"
PORT = 8000


class MockOllamaHandler(BaseHTTPRequestHandler):

    def send_json(self, status_code, data):
        response_body = json.dumps(data).encode("utf-8")

        self.send_response(status_code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(response_body)))
        self.end_headers()

        self.wfile.write(response_body)

    def send_raw(self, status_code, data):
        response_body = data.encode("utf-8")

        self.send_response(status_code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(response_body)))
        self.end_headers()

        self.wfile.write(response_body)

    def do_POST(self):
        if self.path != "/api/chat":
            self.send_error(404, "Not Found")
            return

        content_length = int(self.headers.get("Content-Length", 0))
        body = self.rfile.read(content_length)

        try:
            request_data = json.loads(body.decode("utf-8"))
            if request_data.get("model") == "mock-slow-response":
                time.sleep(3)
            print("\n[Mock Server] Received request:")
            print(json.dumps(request_data, indent=4, ensure_ascii=False))

            model = request_data.get("model", "")

            # Mode 1: Echo request để kiểm tra serialization.
            if model == "mock-echo-request":
                response_data = {
                    "model": model,
                    "created_at": "2026-01-01T00:00:00Z",
                    "message": {
                        "role": "assistant",
                        "content": json.dumps(
                            request_data,
                            ensure_ascii=False
                        )
                    },
                    "done": True,
                    "done_reason": "stop"
                }

                self.send_json(200, response_data)

            # Mode 2: Giả lập HTTP 500.
            elif model == "mock-http-error":
                self.send_json(500, {
                    "error": "Internal Server Error"
                })

            elif model == "mock-redirect":
                self.send_response(302)
                self.send_header("Location", "/api/chat")
                self.send_header("Content-Length", "0")
                self.end_headers()

            elif model == "mock-duplicate-headers":
                response_body = b"duplicate headers"
                self.send_response(200)
                self.send_header("Content-Type", "text/plain")
                self.send_header("X-Duplicate", "first")
                self.send_header("X-Duplicate", "second")
                self.send_header(
                    "Content-Length",
                    str(len(response_body))
                )
                self.end_headers()
                self.wfile.write(response_body)

            # Mode 3: Giả lập response JSON không hợp lệ.
            elif model == "mock-malformed-json":
                self.send_raw(200, "{ invalid json")

            # Mode 4: JSON hợp lệ nhưng thiếu message.
            elif model == "mock-invalid-response":
                self.send_json(200, {
                    "model": model,
                    "done": True,
                    "done_reason": "stop"
                })

            # Mode 5 (WP6.1): content markers for harness HTTP integration tests.
            # Checked only here so the model-selected modes above keep their
            # exact behaviour for existing integration tests.
            elif any(
                "__mock_http_error__" in str(m.get("content", ""))
                for m in request_data.get("messages", [])
                if m.get("role") == "user"
            ):
                self.send_json(500, {
                    "error": "Internal Server Error"
                })

            elif any(
                "__mock_tool_write__" in str(m.get("content", ""))
                for m in request_data.get("messages", [])
                if m.get("role") == "user"
            ):
                messages = request_data.get("messages", [])
                if any(m.get("role") == "tool" for m in messages):
                    self.send_json(200, {
                        "model": model or "mock-model",
                        "created_at": "2026-01-01T00:00:00Z",
                        "message": {
                            "role": "assistant",
                            "content": "http tool done"
                        },
                        "done": True,
                        "done_reason": "stop",
                        "prompt_eval_count": 10,
                        "eval_count": 8
                    })
                else:
                    self.send_json(200, {
                        "model": model or "mock-model",
                        "created_at": "2026-01-01T00:00:00Z",
                        "message": {
                            "role": "assistant",
                            "content": "",
                            "tool_calls": [
                                {
                                    "id": "call_http_1",
                                    "function": {
                                        "name": "write_file",
                                        "arguments": {
                                            "path": "result.txt",
                                            "content": "hello-http",
                                            "overwrite": True
                                        }
                                    }
                                }
                            ]
                        },
                        "done": True,
                        "done_reason": "stop",
                        "prompt_eval_count": 10,
                        "eval_count": 8
                    })

            # Mode mặc định: Response thành công.
            else:
                response_data = {
                    "model": model or "mock-model",
                    "created_at": "2026-01-01T00:00:00Z",
                    "message": {
                        "role": "assistant",
                        "content": "Hello from Mock Ollama Server!"
                    },
                    "done": True,
                    "done_reason": "stop",
                    "prompt_eval_count": 10,
                    "eval_count": 8
                }

                self.send_json(200, response_data)

            print("[Mock Server] Response sent successfully.")

        except json.JSONDecodeError:
            self.send_json(400, {
                "error": "Invalid JSON"
            })

        except (
            BrokenPipeError,
            ConnectionResetError,
            ConnectionAbortedError
        ):
            print("[Mock Server] Client disconnected.")

    def log_message(self, format, *args):
        print(f"[HTTP] {format % args}")


def create_server(host=HOST, port=PORT):
    return HTTPServer((host, port), MockOllamaHandler)


def main():
    server = create_server(HOST, PORT)

    print(f"[Mock Server] Running at http://{HOST}:{PORT}")
    print("[Mock Server] Waiting for requests...")

    try:
        server.serve_forever()

    except KeyboardInterrupt:
        print("\n[Mock Server] Shutting down...")

    finally:
        server.server_close()


if __name__ == "__main__":
    main()
