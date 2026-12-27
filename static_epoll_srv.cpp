#include <iostream>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <sstream>
#include <fstream>
#include <cerrno>
#include <cctype>

#include <sys/socket.h>
#include <sys/epoll.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>

//HTTP请求报文结构
struct HttpRequest {
	std::string method;//请求行第一个字段，方法
	std::string target;//请求路径
	std::string version;//版本
	std::unordered_map<std::string,std::string> headers;//请求头
};

//把文件描述符设置成非阻塞
	//效果:socket的accept/recv/send不再卡住，如果没有数据、连接直接返回-1
bool set_nonblocking(int fd){
			//fcntl(fd,F_GETFL,0)读取这个fd当前的文件状态
	int flags = fcntl(fd,F_GETFL,0);
	if(flags < 0)return 0;
						//flags | O_NONBLOCK把非阻塞位打开
		//fcntl写回标志
	return fcntl(fd,F_SETFL,flags | O_NONBLOCK) == 0;	
}

//每个客户端一条连接单独保存自己的缓冲区和状态
struct Connection {
	std::string inbuf;//收到的请求数据
	std::string outbuf;//待发送响应
	size_t sent = 0;//outbuf已经发送多少字节
	bool responded = false;//是否已经生响应
};

//删除末行\r
void strip_cr(std::string& s){
	if(!s.empty() && s.back() == '\r') s.pop_back();
}

//解析请求行和headers
bool parse_request(const std::string& raw,HttpRequest& req){
	std::istringstream iss(raw);
	std::string line;

	//拿到第一行存进line
	if(!std::getline(iss,line)) return false;
	strip_cr(line);

	//处理请求行存进req
	std::istringstream r1(line);
	if(!(r1 >> req.method >> req.target >> req.version)) return false;
	
	while(std::getline(iss,line))
	{
		strip_cr(line);
		if(line.empty()) break;

		//根据:把请求头分成key和value两部分
		auto pos = line.find(':');
		if(pos == std::string::npos) continue;
		std::string key = line.substr(0,pos);
		std::string value = line.substr(pos+1);
		if(!value.empty() && value.front() == ' ')value.erase(0,1);
		//把请求头和存进对应请求行的哈希表中
		req.headers[key] = value;
	}
	return true;
}

//二进制读取文件到字符串
bool read_file(const std::string& path,std::string& content)
{
	//打开文件				   ios::binary以二进制模式
	std::ifstream in(path,std::ios::binary);
	if(!in) return false;//打开失败

	std::ostringstream ss;
	ss << in.rdbuf();//rdbuf拿到文件流内部缓冲区指针 灌进ostringstream
	content = ss.str();//赋值给字符串
	return true;
}

//返回文件格式
std::string get_content_type(const std::string& path)
{
	//rfind从后向前找
	auto dot = path.rfind('.');
	if(dot == std::string::npos) return "application/octet-stream";

	//把后缀名统一转成小写
	std::string ext = path.substr(dot);
	for(char& c : ext){
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	}

	if(ext == ".html" || ext == ".htm") return "text/html; charset=utf-8";
	if(ext == ".css") return "text/css; charset=utf-8";
	if(ext == ".js") return "application/javascript; charset=utf-8";
	if(ext == ".png") return "image/png";
	if(ext == ".jpg" || ext == ".jpeg") return "image/jpeg";
	if(ext == ".gif") return "image/gif";
	if(ext == ".svg") return "image/svg+xml";
	if(ext == ".ico") return "image/x-icon";
	if(ext == ".txt") return "text/plain; charset=utf-8";
	return "application/octet-stream";
}

//拼接完整HTTP响应报文
std::string make_response(int code,const std::string& reason,const std::string& type,const std::string& body)
{
	std::string res = "HTTP/1.1 " + std::to_string(code) + " " + reason + "\r\n";
	res += "Content-Type: " + type + "\r\n";
	res += "Content-Length: " + std::to_string(body.size()) + "\r\n";
	res += "Connection: close\r\n\r\n";
	res += body;
	return res;
}

//解析函数
std::string build_response(const std::string& raw) {
	HttpRequest req;
	if(!parse_request(raw,req)){
		std::string body = "<h1>400 Bad Request</h1>";
		return make_response(400,"Bad Request",
							"text/html; charset=utf-8",body);
	}

	//处理访问路径
	std::string target = req.target;
		//删除URL的query参数(?后参数)
	auto qpos = target.find('?');
	if(qpos != std::string::npos) target.resize(qpos);

	std::string body,content_type;
	int status = 200;
	std::string reason = "OK";

	//防路径穿越
	if(target.find("..") != std::string::npos) {
		status = 400;
		reason = "Bad Request";
		body = "<h1>400 Bad Request</h1>";
		content_type = "text/html; charset=utf-8";
	} else {
		//拼接本地路径
		if(target == "/") target = "/index.html";
		std::string file_path = "www" + target;

		//读取文件
		if(read_file(file_path,body)) {
			content_type = get_content_type(file_path);
		} else {
			status = 404;
			reason = "Not Found";
			body = "<h1>404 Not Found</h1>";
			content_type = "text/html; charset=utf-8";
		}
	}
	//构造HTTP响应报文
	return make_response(status,reason,content_type,body);
}



int main()
{
	const int PORT = 8080;//固定端口

	//创建套接字socket AF_INET表IPv4 SOCK_STREAM表TCP
	//返回文件描述符
	int listen_fd = socket(AF_INET,SOCK_STREAM,0);
	if(listen_fd < 0){
		perror("socket");
		return 1;
	}


	int opt = 1;				
	//setsockopt允许多个进程/线程bind同一个端口
				//SOL_SOCKET表示在socket这一层 SO_REUSEADDR允许在TIME_WAIT状态重新绑定
					//&opt传参的地址	sizeof(opt)告诉内核这个参数占多少个字节
	if(setsockopt(listen_fd,SOL_SOCKET,SO_REUSEADDR,&opt,sizeof(opt))<0){
		perror("setsockopt");
		close(listen_fd);
		return 1;
	}

	//填充地址结构
		//网络协议规定IP、端口在数据包里统一用大端,高字节放在前面
	sockaddr_in addr{};//IPv4专用结构
	addr.sin_family = AF_INET;//地址族标记IPv4
	addr.sin_addr.s_addr = htonl(INADDR_ANY);//INADDR_ANY监听本机所有IP,htonl把主机字节序转成网络字节序(大端)
	addr.sin_port = htons(PORT);//端口号转大端

	//bind把socket绑定到IP+端口
		//告诉内核以后发到本机IP:端口的连接交给这个listen_fd
	if(bind(listen_fd,(sockaddr*)&addr,sizeof(addr))<0){
		perror("bind");
		close(listen_fd);
		return 1;
	}

	//进入监听状态，等待客户端三次握手完成
					//SOMAXCONN表示已经完成握手等待accept取走的连接队列上限
	if(listen(listen_fd,SOMAXCONN)<0){
		perror("listen");
		return 1;
	}

	//把这个listen_fd设置成非阻塞
	if(!set_nonblocking(listen_fd)){
		perror("set_nonblocking(listen_fd)");
		return 1;
	}

	//创建epoll实例，返回epoll fd。epoll fd用来IO复用
	int epfd = epoll_create1(0);
	if(epfd < 0){
		perror("epoll_create1");
		close(listen_fd);
		return 1;
	}

	//把listen_fd注册到fd里面
		//ev事件配置
	epoll_event ev{};//epoll事件结构体化，零初始化
	ev.events = EPOLLIN;//events关心什么事件 EPOLLIN有数据可读,对于监听socket来说代表有新连接到来
	ev.data.fd = listen_fd;//ev.data联合体，存自己要带回的信息
	//epoll_ctl控制epoll实例
		//epfd:epoll实例 EPOLL_CTL_ADD操作类型,添加一个fd到epoll监听表 listen_fd要监听的文件描述符 &ev事件配置
	if(epoll_ctl(epfd,EPOLL_CTL_ADD,listen_fd,&ev)<0){
		perror("epoll_ctl ADD listen_fd");
		close(epfd);
		close(listen_fd);
		return 1;
	}

	std::cout<<"epoll http server listening on port "<< PORT << std::endl;

	//客户端fd(key):Connection(value)
	std::unordered_map<int,Connection> conns;
	//定义一个数组 成员类型是epoll_event
		//struct epoll_event{uint32_t events事件掩码;epoll_data_t data联合体};
	epoll_event events[64];

	while(true)
	{
		//epoll_wait阻塞等待事件，最多一次返回64个准备就绪fd，-1表示无限等待
			//epoll_wait把准备就绪的epoll_event拷贝到events数组
		int n = epoll_wait(epfd,events,64,-1);
		if(n<0){
			//EINTR表示信号被打断，跳过重新跑循环
			if(errno == EINTR) continue;
				//其他errno值，perror打印原因跳出循环结束
			perror("epoll_wait");
			break;
		}
		for(int i = 0;i < n;++i)
		{
			//逐个取出已经完成握手的客户端连接fd
			int fd = events[i].data.fd;
			uint32_t evs = events[i].events;

			//判断这次就绪的事件是不是监听套接字上来的
			if(fd == listen_fd){
				while(true)
				{
					//从监听套接字上取出来一条完成三次握手的连接
												//输出对端地址 地址长度输出参数  nullptr表示不要这个信息
					int conn_fd = accept(listen_fd,nullptr,nullptr);
					if(conn_fd < 0){
							//EAGAIN EWOULDBLOCK 资源暂时不可用
						if(errno == EAGAIN || errno == EWOULDBLOCK) break;
							//EINTR 被其他信号打断
						if(errno == EINTR) continue;
						perror("accept");
						break;
					}

					//新连接设置成非阻塞
					if(!set_nonblocking(conn_fd)){
						perror("set_nonblocking");
						close(conn_fd);
						continue;
					}

					//把拿到的客户端conn_fd作为key 构造一个空的连接实例 存入哈希表
					conns[conn_fd] = Connection{};

					//新连接加入epoll,监听EPOLLIN（可读，等待客户端发送HTTP请求）
					epoll_event ce{};
					ce.events = EPOLLIN;
					ce.data.fd = conn_fd;
					if(epoll_ctl(epfd,EPOLL_CTL_ADD,conn_fd,&ce) < 0){
						perror("epoll_ctl ADD conn_fd");
						conns.erase(conn_fd);
						close(conn_fd);
					}
				}
				continue;
			}

			//去哈希表找这个fd返回一个迭代器
			auto it = conns.find(fd);
			//没有找到记录->这个fd是孤儿，关闭文件描述符防止泄露
			if(it == conns.end()){
				close(fd);
				continue;
			}

			//引用拿到这个fd对应的连接对象
			Connection& c = it->second;
			bool dead = false;//标记变量，默认当前连接是活的，后面读数据出错/对端关闭时候改变状态,统一走关闭
			
			//可读:非阻塞地recv到EAGAIN
				//判断这个事件是不是包含可读事件 EPOLLIN表示fd可以读
			if(evs & EPOLLIN){
				//缓冲区，标记是否正常关闭连接
				char buf[4096];
				bool peer_eof = false;

				while(true)
				{
						//读取出错标记dead=true
					ssize_t nr = recv(fd,buf,sizeof(buf),0);
					//读取并追加到连接自己的输入缓冲区
					if(nr > 0){
						c.inbuf.append(buf,static_cast<size_t>(nr));
						//限制最大1MB
						if(c.inbuf.size()>1024*1024){
							dead = true;
							break;
						}
					//对端正常结束
					}else if(nr == 0){
						peer_eof = true;
						break;
					//出错
					}else{
						//被其他信号打断
						if(errno == EINTR) continue;
						//内核缓冲区已经空了，读完了退出循环
						if(errno == EAGAIN || errno == EWOULDBLOCK) break;
						dead = true;
						break;
					}
				}

				//请求头收齐了:生成响应
				if(!dead && !c.responded && c.inbuf.find("\r\n\r\n") != std::string::npos){
					c.outbuf = build_response(c.inbuf);
					c.responded = true;

					epoll_event ce{};
						//EPOLLOUT套接字可写事件
					ce.events = EPOLLOUT;
					ce.data.fd = fd;
						//EPOLL_CTL_MOD修改epoll检测的fd关心事件
					if(epoll_ctl(epfd,EPOLL_CTL_MOD,fd,&ce) < 0){
						perror("epoll_ctl_MOD EPOLLOUT");
						dead = true;
					}
				}
				//dead标记读取状态 peer_eof peer_eof  c.responded用来判断有没有生成过响应
				if(!dead && peer_eof && !c.responded) {
					dead = true;
				}
			}

			//如果fd是可写
			if(!dead && (evs & EPOLLOUT)) {
				//循环发送
				while(c.sent < c.outbuf.size())
				{
					ssize_t nw = send(fd,c.outbuf.data()+c.sent,c.outbuf.size()-c.sent,MSG_NOSIGNAL);
					if(nw > 0){
						c.sent += static_cast<size_t>(nw);
					} else if(nw < 0 && errno == EINTR) {
						continue;
					} else if(nw < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
						break;
					} else {
						dead = true;
						break;
					}
				}
				//响应请求发送完毕
				if(c.sent == c.outbuf.size()) dead = true;
			}
			
			if(evs & (EPOLLERR | EPOLLHUP)) {
				dead = true;
			}

			//从epoll删除这个记录
			if(dead) {
				epoll_ctl(epfd,EPOLL_CTL_DEL,fd,nullptr);
				conns.erase(it);
				close(fd);
			}
		}
	}

	close(epfd);
	close(listen_fd);
	return 0;
}
