"""A fragmented or idle client must not block another Kairote async task."""
import socket

from Test.SelfHost import test_http_server as synchronous_http
from Test.SelfHost.test_native_optimizer import NativeCompilerFixture


class AsyncHttpServerTests(NativeCompilerFixture):
    start = synchronous_http.HttpServerTests.start
    receive = synchronous_http.HttpServerTests.receive
    finish = synchronous_http.HttpServerTests.finish

    def server(self, level, limit, timeout=1500, handler="&Default"):
        path = self.work / f"server-{level}.krt"
        path.write_text("""AsyncHttpResponse Default(string path){
AsyncHttpResponse response=default(AsyncHttpResponse);response.status=path==\"/\"?200:404;
response.body=response.status==200?\"Hello, Kairote!\\n\":\"Not Found\\n\";return response;}
int32 main(){return AsyncHttpServer.Run(0,LIMIT,TIMEOUT,HANDLER);}
""".replace("LIMIT", str(limit)).replace("TIMEOUT", str(timeout)).replace("HANDLER", handler))
        from Test.SelfHost.test_native_optimizer import ROOT
        output = path.with_suffix("")
        self.command(ROOT / "examples/async-http-server/Server.krt", path, f"-O{level}", "-o", output)
        return output

    def test_slow_fragmented_client_does_not_block_fast_client(self):
        for level in range(4):
            with self.subTest(level=level):
                process, port = self.start(self.server(level, 4))
                with socket.create_connection(("127.0.0.1", port), timeout=3) as slow:
                    slow.sendall(b"GET / HTTP/1.1\r\nHost: slow\r\n")
                    with socket.create_connection(("127.0.0.1", port), timeout=3) as fast:
                        fast.sendall(b"GET /missing HTTP/1.1\r\nHost: fast\r\n\r\n")
                        self.receive(fast, 404, b"Not Found\n")
                    slow.sendall(b"\r\n")
                    self.receive(slow, 200, b"Hello, Kairote!\n")
                with socket.create_connection(("127.0.0.1", port), timeout=3) as abandoned:
                    abandoned.sendall(b"GET / HT")
                with socket.create_connection(("127.0.0.1", port), timeout=3) as final:
                    final.sendall(b"GET / HTTP/1.1\r\nHost: final\r\n\r\n")
                    self.receive(final, 200, b"Hello, Kairote!\n")
                self.finish(process, port)

    def test_idle_timeout_and_protocol_errors_are_isolated(self):
        for level in range(4):
            with self.subTest(level=level):
                process, port = self.start(self.server(level, 4, timeout=250))
                with socket.create_connection(("127.0.0.1", port), timeout=3) as idle:
                    idle.sendall(b"GET / HTTP/1.1\r\n")
                    with socket.create_connection(("127.0.0.1", port), timeout=3) as fast:
                        fast.sendall(b"GET / HTTP/1.1\r\n\r\n")
                        self.receive(fast, 200, b"Hello, Kairote!\n")
                    self.receive(idle, 408, b"Request Timeout\n")
                with socket.create_connection(("127.0.0.1", port), timeout=3) as method:
                    method.sendall(b"POST / HTTP/1.1\r\n\r\n")
                    response = self.receive(method, 405, b"Method Not Allowed\n")
                    self.assertIn(b"Allow: GET\r\n", response)
                with socket.create_connection(("127.0.0.1", port), timeout=3) as oversized:
                    oversized.sendall(b"GET / HTTP/1.1\r\nX-Large: " + b"a" * 5000)
                    self.receive(oversized, 431, b"Request Header Too Large\n")
                self.finish(process, port)


if __name__ == "__main__":
    import unittest
    unittest.main()
