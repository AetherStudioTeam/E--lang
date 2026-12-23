"""W4 runtime/libs regressions: HTTP example handler exceptions and null handler checks."""
import socket

from Test.SelfHost import test_http_server as synchronous_http
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture, ROOT


class HttpServerNullHandlerTests(NativeCompilerFixture):
    def test_run_rejects_null_handler(self):
        for level in (0, 2):
            with self.subTest(optimization=level):
                path = self.work / f"null-handler-{level}.krt"
                path.write_text(
                    "struct NullHandler{fn(string)->HttpResponse handler;}\n"
                    "int32 main(){NullHandler holder=default(NullHandler);return HttpServer.Run(0,1,holder.handler);}\n")
                output = path.with_suffix("")
                self.command(ROOT / "examples/http-server/Server.krt", path, f"-O{level}", "-o", output)
                result = self.run_process([str(output)], cwd=self.work, env=self.env,
                                          capture_output=True, text=True, timeout=30)
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)


class AsyncHttpServerHandlerExceptionTests(NativeCompilerFixture):
    start = synchronous_http.HttpServerTests.start
    receive = synchronous_http.HttpServerTests.receive
    finish = synchronous_http.HttpServerTests.finish

    def server(self, level, limit, timeout=1500):
        path = self.work / f"exception-server-{level}.krt"
        path.write_text("""AsyncHttpResponse Handler(string path){
if(path=="/fail"){throw (int64)23;}
if(path=="/timeout"){throw (int64)-110;}
AsyncHttpResponse response=default(AsyncHttpResponse);response.status=200;response.body="Hello, Kairote!\\n";return response;}
int32 main(){return AsyncHttpServer.Run(0,LIMIT,TIMEOUT,&Handler);}
""".replace("LIMIT", str(limit)).replace("TIMEOUT", str(timeout)))
        output = path.with_suffix("")
        self.command(ROOT / "examples/async-http-server/Server.krt", path, f"-O{level}", "-o", output)
        return output

    def test_handler_int64_exceptions_return_500(self):
        for level in range(4):
            with self.subTest(level=level):
                process, port = self.start(self.server(level, 3))
                with socket.create_connection(("127.0.0.1", port), timeout=3) as client:
                    client.sendall(b"GET /fail HTTP/1.1\r\nHost: loopback\r\n\r\n")
                    self.receive(client, 500, b"Internal Server Error\n")
                with socket.create_connection(("127.0.0.1", port), timeout=3) as client:
                    client.sendall(b"GET /timeout HTTP/1.1\r\nHost: loopback\r\n\r\n")
                    self.receive(client, 500, b"Internal Server Error\n")
                with socket.create_connection(("127.0.0.1", port), timeout=3) as client:
                    client.sendall(b"GET / HTTP/1.1\r\nHost: loopback\r\n\r\n")
                    self.receive(client, 200, b"Hello, Kairote!\n")
                self.finish(process, port)


if __name__ == "__main__":
    import unittest
    unittest.main()
