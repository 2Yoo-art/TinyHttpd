# TinyHttpd

用 C++17 从零手写的 TCP / HTTP 服务器学习项目。

**TCP echo → 固定 HTTP 响应 → 静态文件服务器 → fork 多进程并发 → epoll 单线程 Reactor → 线程池并发 → epoll + 线程池（Reactor + Worker Pool）**

只依赖 Linux/POSIX 接口和 C++ 标准库，没有第三方依赖。

## 版本演进

| 文件 | 阶段 | 能力 |
|---|---|---|
| `echo_srv.cpp` | v1 · TCP echo | `socket / bind / listen / accept / recv / send`，单线程阻塞，收到什么回什么 |
| `http_srv.cpp` | v2 · 固定 HTTP 响应 | 读完整请求头（到 `\r\n\r\n`），解析请求行和 headers，返回固定的 HTML 页面 |
| `static_http_srv.cpp` | v3 · 静态文件服务器 | 从 `www/` 读文件返回；`/` → `/index.html`；按扩展名设置 `Content-Type`；404；拒绝含 `..` 的路径 |
| `fork_static_http_srv.cpp` | v4 · 多进程并发 | 父进程 `accept`，每个连接 `fork` 一个子进程处理，可同时服务多个客户端 |
| `static_epoll_srv.cpp` | v5 · epoll Reactor | 单线程事件循环：非阻塞 socket + `epoll` + 每连接 `inbuf / outbuf / sent` 状态，处理部分读、部分写 |
| `threadpool_http.cpp` | v6 · 线程池 | 主线程 `accept` 后把连接任务交给固定 4 个工作线程的线程池，工作线程阻塞处理并关闭连接 |
| `epoll_threadpool_http.cpp` | v7 · epoll + 线程池（最新） | 主线程用 epoll 负责所有 socket 读写；收齐请求头后交给线程池做 `build_response`；用 `eventfd` 唤醒主线程发送响应 |
| `ThreadPool.h` | 线程池实现 | `ThreadPool` 类：任务队列、互斥锁、条件变量、`enqueue`、析构时 `join` 全部工作线程 |

**最新版是 `epoll_threadpool_http.cpp`（Reactor 负责 IO，线程池负责业务处理）。**

## 项目结构

```
TinyHttpd/
├── echo_srv.cpp                 # v1 TCP echo
├── http_srv.cpp                 # v2 固定 HTTP 响应
├── static_http_srv.cpp          # v3 单线程静态文件服务器
├── fork_static_http_srv.cpp     # v4 fork 多进程
├── static_epoll_srv.cpp         # v5 epoll 单线程 Reactor
├── threadpool_http.cpp          # v6 线程池
├── epoll_threadpool_http.cpp    # v7 epoll + 线程池（最新）
├── ThreadPool.h                 # 线程池实现
├── CMakeLists.txt
├── .gitignore
├── www/
│   ├── index.html
│   ├── style.css
│   └── hello.txt
└── README.md
```

## 编译（CMake）

需要 CMake 3.16+ 和 C++17 编译器：

```bash
sudo apt install -y cmake build-essential
```

首次配置并编译全部可执行文件：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
```

只编译某个版本（例如最新的 epoll + 线程池版）：

```bash
cmake --build build --target epoll_threadpool_http -j
cmake --build build --target threadpool_http -j
```

> `ThreadPool.h` 被 `threadpool_http.cpp` 和 `epoll_threadpool_http.cpp` 包含。
> CMake 用 `find_package(Threads REQUIRED)` 找到线程库，并把 `Threads::Threads` 链接给 `threadpool_http` 和 `epoll_threadpool_http`。
> CMake 在配置时会把 `www/` 复制到 `build/`；改了 `www/` 后重新执行 `cmake -S . -B build` 即可同步。
> 仅支持 Linux / POSIX 环境（Windows MinGW 没有 `sys/socket.h`、`sys/epoll.h`）。
> 所有版本都监听 `0.0.0.0:8080`，同一时间只能运行一个，切换版本前先 `Ctrl+C`。

不用 CMake 时，线程相关版本要加 `-pthread`：

```bash
g++ -std=c++17 -Wall -Wextra -g -pthread epoll_threadpool_http.cpp -o epoll_threadpool_http
```

## 运行

```bash
./build/epoll_threadpool_http
# 或 cd build && ./epoll_threadpool_http
# 应输出：epoll+threadpool http server listening on port 8080
```

浏览器打开 http://127.0.0.1:8080/ 应该能看到带样式的页面。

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
curl --path-as-is -i http://127.0.0.1:8080/../epoll_threadpool_http.cpp
```

| 请求 | 期望 |
|---|---|
| `GET /` | `200 OK`，`text/html; charset=utf-8` |
| `GET /style.css` | `200 OK`，`text/css; charset=utf-8` |
| `GET /hello.txt` | `200 OK`，`text/plain; charset=utf-8` |
| `GET /nope.html` | `404 Not Found` |
| `GET /../epoll_threadpool_http.cpp` | `400 Bad Request` |

## 并发验证

### epoll + 线程池版（v7）

```bash
ps -T -p $(pgrep -n epoll_threadpool_http)
```

应该看到 **1 个主线程 + 4 个工作线程**（线程数由 `ThreadPool pool(4)` 决定）。

这个版本里，**socket 的 accept/recv/send 全部由主线程的 epoll 负责**，线程池只做 `build_response`。因此开很多个空闲 `nc` 连接不会占住 worker；但如果所有 worker 都在处理请求，新完成的请求会排队等 worker。

终端 A（可以多开几个）打开 `nc 127.0.0.1 8080` 后什么都不发；终端 B：

```bash
curl -s -o /dev/null -w "%{http_code}\n" http://127.0.0.1:8080/
```

应该立刻返回 `200`。

### 其他版本

```bash
for i in $(seq 1 50); do
    curl -s -o /dev/null -w "%{http_code}\n" http://127.0.0.1:8080/ &
done
wait
```

- `fork_static_http_srv`：`ps -ef | grep fork_static_http_srv` 会看到子进程，不应出现 `<defunct>`（僵尸进程）
- `static_epoll_srv`：始终只有一个进程、一个线程
- `threadpool_http`：一个进程，1 个主线程 + 4 个工作线程（`ps -T` 看）
- `epoll_threadpool_http`：一个进程，1 个主线程 + 4 个工作线程；主线程管理所有连接

浏览器 F12 → Network 可以看到：请求 `/` 后，浏览器还会请求 `/style.css`，可能还有 `/favicon.ico`。

## 实现要点

### 公共基础

- **socket 流程**：`socket → setsockopt(SO_REUSEADDR) → bind → listen → accept → recv/send → close`
- **HTTP 读取**：请求可能分多次到达，循环 `recv` 直到 `\r\n\r\n` 出现；限制请求头大小（1MB）防滥用
- **HTTP 解析**：`std::istringstream` 拆请求行（method / target / version），逐行解析 header 放进 `std::unordered_map<std::string, std::string>`
- **响应格式**：状态行和每个 header 都以 `\r\n` 结尾，header 与 body 之间要有一个空行；`Content-Length` 用 `body.size()` 动态计算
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
- `EPOLLIN`：`recv` 循环到 `EAGAIN`；攒到 `\r\n\r\n` 后生成响应，再把该 fd 改成关心 `EPOLLOUT`
- `EPOLLOUT`：`send` 循环到发完或 `EAGAIN`；没发完就保留 `sent` 偏移，下次 `EPOLLOUT` 继续，发完关闭连接
- `EINTR` 重试，`EAGAIN / EWOULDBLOCK` 不是错误，`EPOLLERR / EPOLLHUP` 和 `recv == 0` 时清理连接
- 清理统一走 `epoll_ctl(EPOLL_CTL_DEL)` → `conns.erase(it)` → `close(fd)`
- 使用默认的**水平触发（LT）**，没有用 `EPOLLET`

### 线程池版（v6）

- `ThreadPool` 成员：`std::vector<std::thread> workers_`、`std::queue<std::function<void()>> tasks_`、`std::mutex queue_mutex_`、`std::condition_variable cv_`、`bool stop_`
- 构造时创建 `thread_count` 个线程；每个工作线程循环：`std::unique_lock` + `cv_.wait` 等任务，从队列取走后**出了锁再执行** `task()`
- `enqueue(F&& f)`：`lock_guard` 锁队列，把任务 `emplace` 进队列，解锁后 `notify_one()` 唤醒一个工作线程
- 析构函数：先 `stop_ = true`，`notify_all()` 唤醒所有线程，再对每个 `std::thread` 调用 `join()`
- 主线程：`ThreadPool pool(4);` → `accept` → `pool.enqueue([conn_fd]() { handle_client(conn_fd); });`
- **主线程不能在入队后 `close(conn_fd)`**，必须由工作线程里的 `handle_client` 最后关闭
- 阻塞 IO 的线程池并发上限 ≈ 线程数：一个慢客户端会占住一个工作线程

### epoll + 线程池版（v7）

- 主线程只做 epoll 事件循环和 socket 读写；`conns`（`std::unordered_map<int, Connection>`）**只由主线程访问**，不需要加锁
- 每个连接有状态 `ConnState`：`Reading`（等请求）→ `Processing`（等线程池）→ `Sending`（等 EPOLLOUT 发送）
- 客户端 fd 注册时用 `EPOLLIN | EPOLLONESHOT`；每次事件触发后必须 `EPOLL_CTL_MOD` 重新武装，否则该 fd 之后就收不到事件
- 主线程 `recv` 到 `\r\n\r\n` 后：改为 `Processing`，把 `inbuf` 移进 lambda，`pool.enqueue(...)` 让 worker 调 `build_response`
- worker 完成后把 `{conn_fd, response}` 放进 `done_queue`（由 `done_mutex` 保护），并向 `eventfd` 写 1
- `wake_fd` 也注册在 epoll 上（`EPOLLIN`）；主线程被唤醒后 `read(wake_fd, ...)` 清空计数，加锁把 `done_queue` 交换到本地队列，再逐条处理
- 主线程把对应连接的 `outbuf` 设好，状态改成 `Sending`，用 `EPOLLONESHOT` 重新 `MOD` 成 `EPOLLOUT`
- `EPOLLOUT` 时非阻塞 `send` 循环；部分发送留下 `sent` 偏移下一次继续；发完 `EPOLL_CTL_DEL` + `conns.erase` + `close`
- 处于 `Processing` 时 fd 已被 `EPOLLONESHOT` 禁用，`EPOLLERR/EPOLLHUP` 的清理判断会跳过它，等线程池结果回来再处理
- 线程池只做 CPU/文件读取（`build_response`），不会在 worker 里碰 epoll 或 `conns`；`done_queue` 用互斥锁保护，`std::queue::swap` 减少持锁时间

## STL / C++ 使用点

- `std::string`、`std::istringstream`、`std::unordered_map`、`std::ifstream`、`std::ostringstream`、`std::to_string`
- 线程池：`std::thread`、`std::mutex`、`std::lock_guard`、`std::unique_lock`、`std::condition_variable`、`std::queue`、`std::function`、`std::forward`
- `std::unordered_map<int, Connection>`：epoll 版以 fd 为 key 管理连接状态
- `enum class ConnState`：连接状态机
- 结构化绑定：`for (const auto& [key, value] : req.headers)`
- `std::signal(SIGCHLD, SIG_IGN)`：fork 版自动回收子进程
- 编译标准：C++17

## CMake 配置说明

- `SERVER_TARGETS` 列表包含 7 个目标：`echo_srv`、`http_srv`、`static_http_srv`、`fork_static_http_srv`、`static_epoll_srv`、`threadpool_http`、`epoll_threadpool_http`，每个同名 `.cpp` 生成一个可执行文件
- 使用 `-Wall -Wextra -Wpedantic` 打开编译警告（GCC / Clang）
- 未指定 `CMAKE_BUILD_TYPE` 时默认 `Debug`（带 `-g`）
- `find_package(Threads REQUIRED)` + `target_link_libraries(threadpool_http PRIVATE Threads::Threads)` + `target_link_libraries(epoll_threadpool_http PRIVATE Threads::Threads)`
- `file(COPY ...)` 把 `www/` 复制到构建目录
- `build/` 已在 `.gitignore`，不提交

## 已知限制 / 可以继续做的

- 只处理简单的 `GET`：不支持 POST、请求体、chunked、Keep-Alive、URL 解码、HTTP/2
- epoll 版是单线程的，`read_file` 仍同步读文件，超大文件会阻塞事件循环（v7 已把读文件移到线程池）
- 线程池固定 4 个线程，没有动态扩容、没有任务队列上限/背压；任务抛异常会终止工作线程
- epoll + 线程池版仍是每个请求一次连接，没有超时断开，没有空闲连接清理
- 路径防护只是拒绝 `..`，没有用 `realpath` 做完整目录校验，也没有处理符号链接
- 没有 TLS/HTTPS、没有文件日志、没有单元测试
- `fork` 版每个连接一个进程，进程开销大；作为并发模型的学习过程保留
