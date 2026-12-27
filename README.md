# Tcp_echo_server → TinyHttpd

用 C++17 从零手写的 TCP / HTTP 服务器学习项目：从一个最基础的 TCP echo server，逐步迭代到

**TCP echo → 固定 HTTP 响应 → 静态文件服务器 → fork 多进程并发 → epoll 单线程 Reactor 并发**

只依赖 Linux/POSIX 系统接口和 C++ 标准库，没有第三方依赖。

## 版本演进

| 文件 | 阶段 | 能力 |
|---|---|---|
| `echo_srv.cpp` | v1 · TCP echo | `socket / bind / listen / accept / recv / send`，单线程阻塞，收到什么回什么 |
| `http_srv.cpp` | v2 · 固定 HTTP 响应 | 读完整请求头（到 `\r\n\r\n`），解析请求行和 headers，返回固定的 HTML 页面 |
| `static_http_srv.cpp` | v3 · 静态文件服务器 | 从 `www/` 读文件返回；`/` → `/index.html`；按扩展名设置 `Content-Type`；404；拒绝含 `..` 的路径 |
| `fork_static_http_srv.cpp` | v4 · 多进程并发 | v3 的基础上，父进程 `accept`，每个连接 `fork` 一个子进程处理，可以同时服务多个客户端 |
| `static_epoll_srv.cpp` | v5 · epoll Reactor（最终版） | 单线程事件循环：非阻塞 socket + `epoll` + 每连接 `inbuf / outbuf / sent` 状态，处理部分读、部分写；不再需要 `fork` |
| `epoll_static_http_srv.cpp` | v5 · epoll 参考实现 | 与 v5 同思路的精简参考版，功能等价，可以对照阅读 |

**最终版是 `static_epoll_srv.cpp`。** 前几个版本保留下来，展示并发模型的迭代过程。

## 项目结构

```
Tcp_echo_server/
├── echo_srv.cpp
├── http_srv.cpp
├── static_http_srv.cpp
├── fork_static_http_srv.cpp
├── static_epoll_srv.cpp           # v5 最终版：epoll 单线程 Reactor
├── epoll_static_http_srv.cpp      # v5 参考实现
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
g++ -std=c++17 -Wall -Wextra -g static_epoll_srv.cpp -o static_epoll_srv
g++ -std=c++17 -Wall -Wextra -g epoll_static_http_srv.cpp -o epoll_static_http_srv
```

> 仅支持 Linux / POSIX 环境。所有版本都监听 `0.0.0.0:8080`，同一时间只能运行其中一个，换版本前先 `Ctrl+C` 停掉旧的。

## 运行

在项目根目录运行（静态文件版本需要读取当前目录下的 `www/`）：

```bash
./static_epoll_srv
# 应输出：epoll http server listening on port 8080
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
curl --path-as-is -i http://127.0.0.1:8080/../static_epoll_srv.cpp
```

| 请求 | 期望 |
|---|---|
| `GET /` | `200 OK`，`text/html; charset=utf-8` |
| `GET /style.css` | `200 OK`，`text/css; charset=utf-8` |
| `GET /hello.txt` | `200 OK`，`text/plain; charset=utf-8` |
| `GET /nope.html` | `404 Not Found` |
| `GET /../static_epoll_srv.cpp` | `400 Bad Request` |

## 并发验证

`fork_static_http_srv`（多进程）和 `static_epoll_srv`（epoll 单线程）都支持同时处理多个连接。

终端 A 打开 `nc 127.0.0.1 8080` 后什么都不发、保持连接；终端 B 执行：

```bash
curl -s -o /dev/null -w "%{http_code}\n" http://127.0.0.1:8080/
```

应立刻返回 `200`，不会被终端 A 的连接卡住。

也可以并发压一下：

```bash
for i in $(seq 1 50); do
    curl -s -o /dev/null -w "%{http_code}\n" http://127.0.0.1:8080/ &
done
wait
```

- `fork_static_http_srv`：可以用 `ps -ef | grep fork_static_http_srv` 看到子进程，且不应该出现 `<defunct>`（僵尸进程）
- `static_epoll_srv`：始终只有一个进程，所有连接都在同一线程的事件循环里处理

浏览器按 F12 → Network 可以看到：请求 `/` 后，浏览器还会自己请求 `/style.css`，还可能请求 `/favicon.ico`。

## 实现要点

### 公共基础

- **socket 流程**：`socket → setsockopt(SO_REUSEADDR) → bind → listen → accept → recv/send → close`
- **HTTP 读取**：请求可能分多次到达，循环 `recv` 直到 `\r\n\r\n` 出现；限制请求头大小（1MB）防滥用
- **HTTP 解析**：`std::istringstream` 拆请求行（method / target / version），逐行解析 header 放进 `std::unordered_map<std::string, std::string>`
- **响应格式**：状态行、header 都用 `\r\n` 结尾，header 与 body 之间要有一个空行；`Content-Length` 用 `body.size()` 动态计算
- **发送**：使用 `MSG_NOSIGNAL`，客户端提前断开时不会触发 `SIGPIPE` 杀死进程
- **静态文件**：`std::ifstream` 以二进制读取；按扩展名返回 MIME（html/css/js/png/jpg/gif/svg/ico/txt）
- **路径防护**：`target` 里出现 `..` 直接返回 `400 Bad Request`

### fork 版（v4）

- 父进程 `fork` 后立刻 `close(conn_fd)`，回去 `accept` 下一个
- 子进程先 `close(listen_fd)`，调用 `handle_client(conn_fd)`，最后用 `_exit(0)`
- `std::signal(SIGCHLD, SIG_IGN)` 让内核自动回收子进程，避免僵尸进程
- `_exit` 不刷新 iostream 缓冲，退出前调用 `std::cout.flush()`

### epoll 版（v5）

- `set_nonblocking()` 用 `fcntl(F_GETFL / F_SETFL)` 给 `listen_fd` 和每个 `conn_fd` 加上 `O_NONBLOCK`
- `epoll_create1(0)` 创建实例，`epoll_ctl(EPOLL_CTL_ADD/MOD/DEL)` 管理 listen fd 和连接 fd
- `accept` 要循环到 `EAGAIN`，把连接队列里的新连接全部取出来
- 每个连接用 `Connection { inbuf, outbuf, sent, responded }` 保存状态，`std::unordered_map<int, Connection>` 以 fd 为 key
- `EPOLLIN`：`recv` 循环到 `EAGAIN`；攒到 `\r\n\r\n` 后用 `build_response()` 生成响应，再把该 fd 改成关心 `EPOLLOUT`
- `EPOLLOUT`：`send` 循环到发完或 `EAGAIN`；没发完就留 `sent` 偏移，下次 `EPOLLOUT` 继续，发完关闭连接
- `EINTR` 要重试，`EAGAIN / EWOULDBLOCK` 不是错误，`EPOLLERR / EPOLLHUP` 和 `recv == 0` 时清理连接
- 清理统一走 `epoll_ctl(EPOLL_CTL_DEL)` → `conns.erase(it)` → `close(fd)`
- 使用默认的**水平触发（LT）**，没有用 `EPOLLET`

## STL / C++ 使用点

- `std::string`、`std::istringstream`、`std::unordered_map`、`std::ifstream`、`std::ostringstream`、`std::to_string`
- `std::unordered_map<int, Connection>`：epoll 版以 fd 为 key 管理连接状态
- 结构化绑定：`for (const auto& [key, value] : req.headers)`
- `std::signal(SIGCHLD, SIG_IGN)`：fork 版自动回收子进程
- 编译标准：C++17

## 已知限制 / 可以继续做的

- 只处理简单的 `GET`：不支持 POST、请求体、chunked、Keep-Alive、URL 解码、HTTP/2
- epoll 版是单线程的；`read_file` 仍然是同步读文件，遇到超大文件会阻塞整个事件循环
- 没有空闲连接超时、没有 `EPOLLET` 边缘触发优化
- 路径防护只是简单拒绝 `..`，没有用 `realpath` 做完整的目录规范校验，也没有处理符号链接
- 没有 TLS/HTTPS、没有文件日志、没有单元测试
- `fork` 版每个连接一个进程，进程开销大；epoll 版已经替换了这种模型，但 fork 版作为学习过程保留
