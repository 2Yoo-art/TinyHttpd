#include <iostream>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <string>
#include <sstream>
#include <unordered_map>
#include <fstream>
#include <cctype>
#include <cerrno>
#include <queue>
#include <mutex>
#include <utility>

#include <sys/socket.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>

#include "ThreadPool.h"

struct HttpRequest {
    std::string method;
    std::string target;
    std::string version;
    std::unordered_map<std::string, std::string> headers;
};

std::string get_content_type(const std::string& path)
{
    auto dot = path.rfind('.');
    if (dot == std::string::npos) return "application/octet-stream";

    std::string ext = path.substr(dot);
    for (char& c : ext) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }

    if (ext == ".html" || ext == ".htm") return "text/html; charset=utf-8";
    if (ext == ".css")  return "text/css; charset=utf-8";
    if (ext == ".js")   return "application/javascript; charset=utf-8";
    if (ext == ".png")  return "image/png";
    if (ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
    if (ext == ".gif")  return "image/gif";
    if (ext == ".svg")  return "image/svg+xml";
    if (ext == ".ico")  return "image/x-icon";
    if (ext == ".txt")  return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

bool read_file(const std::string& path, std::string& content)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;

    std::ostringstream ss;
    ss << in.rdbuf();
    content = ss.str();
    return true;
}

void strip_cr(std::string& s)
{
    if (!s.empty() && s.back() == '\r') s.pop_back();
}

bool parse_request(const std::string& raw, HttpRequest& req)
{
    std::istringstream iss(raw);
    std::string line;

    if (!std::getline(iss, line)) return false;
    strip_cr(line);

    std::istringstream rl(line);
    if (!(rl >> req.method >> req.target >> req.version)) return false;

    while (std::getline(iss, line)) {
        strip_cr(line);
        if (line.empty()) break;

        auto pos = line.find(':');
        if (pos == std::string::npos) continue;

        std::string key = line.substr(0, pos);
        std::string value = line.substr(pos + 1);
        if (!value.empty() && value.front() == ' ') value.erase(0, 1);

        req.headers[key] = value;
    }
    return true;
}

std::string make_response(int code, const std::string& reason,
                          const std::string& type, const std::string& body)
{
    std::string res = "HTTP/1.1 " + std::to_string(code) + " " + reason + "\r\n";
    res += "Content-Type: " + type + "\r\n";
    res += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    res += "Connection: close\r\n\r\n";
    res += body;
    return res;
}

// 纯计算：解析请求 + 读静态文件 + 生成响应（在线程池里执行）
std::string build_response(const std::string& raw)
{
    HttpRequest req;
    if (!parse_request(raw, req)) {
        std::string body = "<h1>400 Bad Request</h1>";
        return make_response(400, "Bad Request",
                             "text/html; charset=utf-8", body);
    }

    std::string target = req.target;
    auto qpos = target.find('?');
    if (qpos != std::string::npos) target.resize(qpos);

    std::string body, content_type;
    int status = 200;
    std::string reason = "OK";

    if (target.find("..") != std::string::npos) {
        status = 400;
        reason = "Bad Request";
        body = "<h1>400 Bad Request</h1>";
        content_type = "text/html; charset=utf-8";
    } else {
        if (target == "/") target = "/index.html";
        std::string file_path = "www" + target;

        if (read_file(file_path, body)) {
            content_type = get_content_type(file_path);
        } else {
            status = 404;
            reason = "Not Found";
            body = "<h1>404 Not Found</h1>";
            content_type = "text/html; charset=utf-8";
        }
    }

    return make_response(status, reason, content_type, body);
}

enum class ConnState {
    Reading,      // epoll 正在等请求数据
    Processing,   // 已把请求交给线程池，等它生成响应
    Sending       // 正在通过 EPOLLOUT 发响应
};

struct Connection {
    std::string inbuf;      // 已收到、还没凑齐的请求
    std::string outbuf;     // 线程池生成好的响应
    size_t sent = 0;        // outbuf 已发送字节数
    ConnState state = ConnState::Reading;
};

bool set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return false;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

int main()
{
    const int PORT = 8080;

    int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        return 1;
    }

    int opt = 1;
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt");
        close(listen_fd);
        return 1;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(PORT);

    if (bind(listen_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(listen_fd);
        return 1;
    }

    if (listen(listen_fd, SOMAXCONN) < 0) {
        perror("listen");
        close(listen_fd);
        return 1;
    }

    if (!set_nonblocking(listen_fd)) {
        perror("set_nonblocking(listen_fd)");
        close(listen_fd);
        return 1;
    }

    int epfd = epoll_create1(0);
    if (epfd < 0) {
        perror("epoll_create1");
        close(listen_fd);
        return 1;
    }

    epoll_event listen_ev{};
    listen_ev.events = EPOLLIN;
    listen_ev.data.fd = listen_fd;
    if (epoll_ctl(epfd, EPOLL_CTL_ADD, listen_fd, &listen_ev) < 0) {
        perror("epoll_ctl ADD listen_fd");
        close(epfd);
        close(listen_fd);
        return 1;
    }

    // eventfd：工作线程写好响应后往这里写 1，唤醒 epoll_wait
    int wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wake_fd < 0) {
        perror("eventfd");
        close(epfd);
        close(listen_fd);
        return 1;
    }

    epoll_event wake_ev{};
    wake_ev.events = EPOLLIN;
    wake_ev.data.fd = wake_fd;
    if (epoll_ctl(epfd, EPOLL_CTL_ADD, wake_fd, &wake_ev) < 0) {
        perror("epoll_ctl ADD wake_fd");
        close(wake_fd);
        close(epfd);
        close(listen_fd);
        return 1;
    }

    // 工作线程完成后把 {conn_fd, response} 放进来
    std::mutex done_mutex;
    std::queue<std::pair<int, std::string>> done_queue;

    ThreadPool pool(4);

    std::cout << "epoll+threadpool http server listening on port " << PORT << std::endl;

    std::unordered_map<int, Connection> conns;
    epoll_event events[64];

    auto mod_events = [epfd](int fd, uint32_t mask) {
        epoll_event ev{};
        ev.events = mask;
        ev.data.fd = fd;
        return epoll_ctl(epfd, EPOLL_CTL_MOD, fd, &ev) == 0;
    };

    while (true) {
        int n = epoll_wait(epfd, events, 64, -1);
        if (n < 0) {
            if (errno == EINTR) continue;
            perror("epoll_wait");
            break;
        }

        for (int i = 0; i < n; ++i) {
            int fd = events[i].data.fd;
            uint32_t evs = events[i].events;

            // 1) 新连接到来
            if (fd == listen_fd) {
                while (true) {
                    int conn_fd = accept(listen_fd, nullptr, nullptr);
                    if (conn_fd < 0) {
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        if (errno == EINTR) continue;
                        perror("accept");
                        break;
                    }

                    if (!set_nonblocking(conn_fd)) {
                        perror("set_nonblocking(conn_fd)");
                        close(conn_fd);
                        continue;
                    }

                    conns[conn_fd] = Connection{};

                    // 注意：连接 fd 用 EPOLLONESHOT，每次事件后要手动 MOD 重新武装
                    epoll_event ce{};
                    ce.events = EPOLLIN | EPOLLONESHOT;
                    ce.data.fd = conn_fd;
                    if (epoll_ctl(epfd, EPOLL_CTL_ADD, conn_fd, &ce) < 0) {
                        perror("epoll_ctl ADD conn_fd");
                        conns.erase(conn_fd);
                        close(conn_fd);
                    }
                }
                continue;
            }

            // 2) 线程池有结果了
            if (fd == wake_fd) {
                uint64_t counter;
                while (read(wake_fd, &counter, sizeof(counter)) > 0) {
                    // 把 eventfd 计数读空即可
                }

                std::queue<std::pair<int, std::string>> local;
                {
                    std::lock_guard<std::mutex> lock(done_mutex);
                    local.swap(done_queue);
                }

                while (!local.empty()) {
                    auto item = std::move(local.front());
                    local.pop();

                    int cfd = item.first;
                    auto cit = conns.find(cfd);
                    if (cit == conns.end()) continue;

                    Connection& c = cit->second;
                    if (c.state != ConnState::Processing) continue;

                    c.outbuf = std::move(item.second);
                    c.sent = 0;
                    c.state = ConnState::Sending;

                    if (!mod_events(cfd, EPOLLOUT | EPOLLONESHOT)) {
                        perror("epoll_ctl MOD EPOLLOUT");
                        epoll_ctl(epfd, EPOLL_CTL_DEL, cfd, nullptr);
                        conns.erase(cit);
                        close(cfd);
                    }
                }
                continue;
            }

            // 3) 普通客户端连接
            auto it = conns.find(fd);
            if (it == conns.end()) {
                close(fd);
                continue;
            }

            Connection& c = it->second;
            bool dead = false;

            // 可读：非阻塞 recv；收齐请求头后交给线程池
            if (evs & EPOLLIN) {
                char buf[4096];
                bool peer_eof = false;

                while (true) {
                    ssize_t nr = recv(fd, buf, sizeof(buf), 0);
                    if (nr > 0) {
                        c.inbuf.append(buf, static_cast<size_t>(nr));
                        if (c.inbuf.size() > 1024 * 1024) {
                            dead = true;
                            break;
                        }
                    } else if (nr == 0) {
                        peer_eof = true;
                        break;
                    } else {
                        if (errno == EINTR) continue;
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        dead = true;
                        break;
                    }
                }

                if (!dead && c.state == ConnState::Reading &&
                    c.inbuf.find("\r\n\r\n") != std::string::npos) {
                    c.state = ConnState::Processing;

                    int cfd = fd;
                    std::string raw = std::move(c.inbuf);

                    // 真正的解析、读文件、组响应放到线程池里做
                    pool.enqueue([cfd, raw = std::move(raw),
                                  &done_mutex, &done_queue, wake_fd]() {
                        std::string resp = build_response(raw);

                        {
                            std::lock_guard<std::mutex> lock(done_mutex);
                            done_queue.push({cfd, std::move(resp)});
                        }

                        uint64_t one = 1;
                        ssize_t wr = write(wake_fd, &one, sizeof(one));
                        (void)wr;
                    });
                } else if (!dead) {
                    if (peer_eof) {
                        dead = true;
                    } else if (c.state == ConnState::Reading) {
                        // 请求头还没收齐，重新武装 EPOLLIN
                        if (!mod_events(fd, EPOLLIN | EPOLLONESHOT)) {
                            perror("epoll_ctl MOD EPOLLIN");
                            dead = true;
                        }
                    }
                }
            }

            // 可写：把线程池生成的响应发完
            if (!dead && c.state == ConnState::Sending && (evs & EPOLLOUT)) {
                while (c.sent < c.outbuf.size()) {
                    ssize_t nw = send(fd, c.outbuf.data() + c.sent,
                                      c.outbuf.size() - c.sent, MSG_NOSIGNAL);
                    if (nw > 0) {
                        c.sent += static_cast<size_t>(nw);
                    } else if (nw < 0 && errno == EINTR) {
                        continue;
                    } else if (nw < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                        break;
                    } else {
                        dead = true;
                        break;
                    }
                }

                if (!dead) {
                    if (c.sent == c.outbuf.size()) {
                        dead = true;      // 发完，关闭连接
                    } else if (!mod_events(fd, EPOLLOUT | EPOLLONESHOT)) {
                        perror("epoll_ctl MOD EPOLLOUT");
                        dead = true;
                    }
                }
            }

            // Processing 状态下 fd 已被 EPOLLONESHOT 关闭，要等线程池结果
            if (!dead && c.state != ConnState::Processing &&
                (evs & (EPOLLERR | EPOLLHUP))) {
                dead = true;
            }

            if (dead) {
                epoll_ctl(epfd, EPOLL_CTL_DEL, fd, nullptr);
                conns.erase(it);
                close(fd);
            }
        }
    }

    close(wake_fd);
    close(epfd);
    close(listen_fd);
    return 0;
}
