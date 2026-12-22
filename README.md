# Tcp_echo_server → TinyHttpd

用 C++17 从零手写的 TCP / HTTP 服务器学习项目：从一个最基础的 TCP echo server，逐步迭代到支持静态文件、MIME、404、路径穿越防护和 `fork` 多进程并发的静态 HTTP 服务器。

只依赖 Linux/POSIX 系统接口和 C++ 标准库，没有第三方依赖。

## 版本演进

| 文件 | 阶段 | 能力 |
|---|---|---|
| `echo_srv.cpp` | v1 · TCP echo | `socket / bind / listen / accept / recv / send`，单线程阻塞，收到什么回什么 |
| `http_srv.cpp` | v2 · 固定 HTTP 响应 | 读完整请求头（到 `\r\n\r\n`），解析请求行和 headers，返回固定的 HTML 页面 |
| `static_http_srv.cpp` | v3 · 静态文件服务器 | 从 `www/` 读文件返回；`/` → `/index.html`；按扩展名设置 `Content-Type`；404；拒绝含 `..` 的路径 |
| `fork_static_http_srv.cpp` | v4 · 多进程并发 | v3 的基础上，父进程 `accept`，每个连接 `fork` 一个子进程处理，可以同时服务多个客户端 |

**最终版是 `fork_static_http_srv.cpp`。** 前三个版本保留下来，展示迭代过程。

## 项目结构

```
Tcp_echo_server/
├── echo_srv.cpp
├── http_srv.cpp
├── static_http_srv.cpp
├── fork_static_http_srv.cpp
├── www/
│   ├── index.html
│   ├── style.css
│   └── hello.txt
└── README.md
```

## 编译

每个 `.cpp` 都有独立的 `main()`，需要分别编译：

```bash
g++ -std=c++17 -Wall -Wextra -g echo_srv.cpp -o echo_srv
g++ -std=c++17 -Wall -Wextra -g http_srv.cpp -o http_srv
g++ -std=c++17 -Wall -Wextra -g static_http_srv.cpp -o static_http_srv
g++ -std=c++17 -Wall -Wextra -g fork_static_http_srv.cpp -o fork_static_http_srv
```

> 仅支持 Linux / POSIX 环境。所有版本都监听 `0.0.0.0:8080`，同一时间只能运行其中一个，换版本前先 `Ctrl+C` 停掉旧的。

## 运行

在项目根目录运行（静态文件版本需要读取当前目录下的 `www/`）：

```bash
./fork_static_http_srv
# 应输出：echo server listening on port 8080
```

浏览器打开：

```
http://127.0.0.1:8080/
```

应该看到一个带样式（蓝色标题）的页面。

## 功能验证

```bash
# 首页
curl -i http://127.0.0.1:8080/

# 静态文件
curl -i http://127.0.0.1:8080/style.css
curl -i http://127.0.0.1:8080/hello.txt

# 404
curl -i http://127.0.0.1:8080/nope.html

# 路径穿越：必须返回 400，不能返回源文件内容
curl --path-as-is -i http://127.0.0.1:8080/../fork_static_http_srv.cpp
```

| 请求 | 期望 |
|---|---|
| `GET /` | `200 OK`，`text/html; charset=utf-8` |
| `GET /style.css` | `200 OK`，`text/css; charset=utf-8` |
| `GET /hello.txt` | `200 OK`，`text/plain; charset=utf-8` |
| `GET /nope.html` | `404 Not Found` |
| `GET /../fork_static_http_srv.cpp` | `400 Bad Request` |

**并发验证**（针对 `fork_static_http_srv`）：

终端 A 打开 `nc 127.0.0.1 8080` 后什么都不发、保持连接；终端 B 执行：

```bash
curl -s -o /dev/null -w "%{http_code}\n" http://127.0.0.1:8080/
```

应立刻返回 `200`，不会被终端 A 的连接卡住。

还可以检查没有僵尸进程：

```bash
ps -ef | grep http_server | grep -v grep
```

## 实现要点

- **socket 流程**：`socket → setsockopt(SO_REUSEADDR) → bind → listen → accept → recv/send → close`
- **HTTP 读取**：请求可能分多次到达，循环 `recv` 直到 `\r\n\r\n` 出现；限制请求头大小（1MB）防滥用
- **HTTP 解析**：`std::istringstream` 拆请求行（method / target / version），逐行解析 header 放进 `std::unordered_map<std::string, std::string>`
- **响应格式**：状态行、header 都用 `\r\n` 结尾，header 与 body 之间要有一个空行；`Content-Length` 用 `body.size()` 动态计算
- **发送**：`send_all()` 循环处理“一次没发完”；使用 `MSG_NOSIGNAL` 避免客户端提前断开时触发 `SIGPIPE`
- **静态文件**：`std::ifstream` 以二进制读取；按扩展名返回 MIME（html/css/js/png/jpg/gif/svg/ico/txt）
- **路径防护**：`target` 里出现 `..` 直接返回 `400 Bad Request`
- **`fork` 并发**：
  - 父进程 `fork` 后立刻 `close(conn_fd)`，回去 `accept` 下一个
  - 子进程先 `close(listen_fd)`，调用 `handle_client(conn_fd)`，最后用 `_exit(0)`
  - `std::signal(SIGCHLD, SIG_IGN)` 让内核自动回收子进程，避免僵尸进程
  - `_exit` 不刷新 iostream 缓冲，退出前调用 `std::cout.flush()`

## STL / C++ 使用点

- `std::string`、`std::istringstream`、`std::unordered_map`、`std::ifstream`、`std::ostringstream`、`std::to_string`
- 结构化绑定：`for (const auto& [key, value] : req.headers)`
- `std::signal(SIGCHLD, SIG_IGN)`：子进程自动回收
- 编译标准：C++17

## 已知限制 / 可以继续做的

- 只处理简单的 `GET`：不支持 POST、请求体、chunked、Keep-Alive、URL 解码、HTTP/2
- `fork` 版每个连接一个进程，高并发下进程开销大；下一步可以改写为线程池或 `epoll` + Reactor
- 路径防护只是简单拒绝 `..`，没有用 `realpath` 做完整的目录规范校验，也没有处理符号链接
- 没有 TLS/HTTPS、没有日志文件、没有单元测试
- `setsockopt`、`inet_ntop` 等部分系统调用的返回值暂未检查
