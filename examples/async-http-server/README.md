# 异步 HTTP 示例

```sh
build/selfhost/stage2/program examples/async-http-server/Server.krt \
  examples/async-http-server/Program.krt --linker /absolute/ArkLink \
  -O2 -o build/async-http-server
build/async-http-server
```

服务监听 `127.0.0.1:8080`，`GET /` 返回问候，其他路径返回 404。每个连接单独等待输入和输出；一个请求尚未接收完整时，事件循环继续推进其他客户端。请求头上限为 4096 字节，读取和写入期限为五秒。响应后先半关闭写方向，再在有限期限内排空输入，最后关闭连接。

`Run(port, connection_limit, timeout_ms, handler)` 可指定端口、接收连接数量、期限和返回 `AsyncHttpResponse` 的处理器。端口 0 由操作系统分配，并输出 `PORT=...`；连接数量 0 持续监听。处理器及返回正文由调用方持有至 `Run` 返回，传入处理器的路径仅在当次调用中有效。

标准库和服务器均使用 Kairote 实现。Python 测试只负责启动编译器、运行产物和创建真实 TCP 客户端：

```sh
SELFHOST_COMPILER=/absolute/candidate/program ARKLINK=/absolute/ArkLink \
python3 -m unittest Test.SelfHost.test_async_http_server -v
```

这是 Linux x86-64 的 HTTP/1.x 教学与编译回归示例，提供单次请求及连接关闭，不包含 TLS、HTTP keep-alive、请求正文解析或 HTTP/2。
