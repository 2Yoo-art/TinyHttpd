#include <iostream>
#include <cstdio>
#include <cstring>//memset这类字符串/内存函数
#include <sstream>//字符串流
#include <string>
#include <unordered_map>
#include <fstream>//读取本地静态文件
#include <cctype>//tolower转小写

#include <sys/socket.h>//socket/bind/listen/accept/send
#include <netinet/in.h>//sockaddr_in/htons/htonl
#include <arpa/inet.h>//IP转换
#include <unistd.h>//close

#include "ThreadPool.h"//线程池头文件

struct HttpRequest {
	std::string method;
	std::string target;
	std::string version;
	std::unordered_map<std::string,std::string> headers;	
};

//读请求文件
bool read_request(int conn_fd,std::string& raw)
{
	char buf[1024];
	while(raw.find("\r\n\r\n") == std::string::npos)
	{
		//先追加数据再判断这一段里面有没有\r\n\r\n
		ssize_t n = recv(conn_fd,buf,sizeof(buf),0);
		if(n<=0) return false;
		raw.append(buf,static_cast<size_t>(n));
		if(raw.size()>1024*1024) return false;
	}
	return true;
}

void strip_cr(std::string& s)
{
	if(!s.empty()&&s.back()=='\r') s.pop_back();
}
//解析原始报文
bool parse_request(std::string& raw,HttpRequest& req)
{
	std::istringstream iss(raw);
	std::string line;
	if(!std::getline(iss,line)) return false;
	strip_cr(line);
	std::istringstream rl(line);
	if(!(rl>>req.method>>req.target>>req.version)) return false;
	while(std::getline(iss,line))
	{
		strip_cr(line);
		if(line.empty()) break;
		auto pos = line.find(':');
		if(pos == std::string::npos) continue;
		std::string key = line.substr(0,pos);
		std::string value = line.substr(pos+1);
		if(!value.empty() && value.front() == ' ') value.erase(0,1);
		req.headers[key] = value;
	}
	return true;
}

//读文件/返回文件类型
bool read_file(const std::string& path,std::string& content)
{
	//以二进制读文件
	std::ifstream in(path,std::ios::binary);
	if(!in) return false;
	std::ostringstream ss;
	ss << in.rdbuf();//文件灌进
	content = ss.str();
	return true;
}
std::string get_content_type(const std::string& path)
{
	auto dot = path.rfind('.');
	if(dot == std::string::npos) return "application/octet-stream";	
	std::string ext = path.substr(dot);
	for(char& c : ext)
	{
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

//构造响应报文
std::string make_response(int code,const std::string& reason,
							const std::string& type,const std::string& body)
{
	//to_string把数字转成string
	std::string res = "HTTP/1.1 " + std::to_string(code) + " " + reason + "\r\n";
	res += "Content-Type: " + type + "\r\n";
	res += "Content-Length: " + std::to_string(body.size()) + "\r\n";
	res += "Connection: close\r\n\r\n";
	res += body;
	return res;
}

//发送响应
bool send_all(int fd,const std::string& data)
{
	size_t sent = 0;
	while(sent < data.size())
	{
		ssize_t k = send(fd,data.data()+sent,data.size()-sent,MSG_NOSIGNAL);
		if(k<=0)return false;
		sent += static_cast<size_t>(k);
	}
	return true;
}

//一个工作线程处理一个任务
void handle_client(int conn_fd)
{
	//读请求存入
	std::string raw;
	if(!read_request(conn_fd,raw)){
		std::cerr<<"failed to read request\n";
		close(conn_fd);
		return;
	}
	//拆分成HTTP
	HttpRequest req;
	if(!parse_request(raw,req)){
		std::cerr<<"bad request\n";
		close(conn_fd);
		return;
	}
	//截断?后查询参数
	std::string target = req.target;
	auto qpos = target.find('?');
	if(qpos != std::string::npos) target.resize(qpos);

	//响应
	std::string body,content_type;
	int status = 200;
	std::string reason = "OK";
		//防路径穿越
	if(target.find("..") != std::string::npos){
		status = 400;
		reason = "Bad Request";
		body = "<h1>400 Bad Request</h1>";
		content_type = "text/html; charset=utf-8";
	} else{
		//浏览器第一次发送连接路径是/，然后渲染了这个页面
		if(target == "/") target = "/index.html";
		std::string file_path = "www" + target;

		if(read_file(file_path,body)){
			content_type = get_content_type(file_path);
		}else{
			status = 404;
			reason = "Not Found";
			body = "<h1>404 Not Found</h1>";
			content_type = "text/html; charset=utf-8";
		}
	}
	//组装报文
	std::string response = make_response(status,reason,content_type,body);
	//发送响应
	if(!send_all(conn_fd,response)){
		perror("send");
	}
	close(conn_fd);
}


int main()
{
	//创建TCP监听套接字
	int listen_fd = socket(AF_INET,SOCK_STREAM,0);
	if(listen_fd<0){
		perror("socket");
		return 1;
	}
	int opt = 1;
	//服务器退出后端口还在TIME_WAIT状态时候就可以再次bine这个端口
	if(setsockopt(listen_fd,SOL_SOCKET,SO_REUSEADDR,&opt,sizeof(opt))<0){
		perror("setsockopt");
		close(listen_fd);
		return 1;
	}
	//填充地址结构:IPv4 监听全部网卡 端口8080
	const int PORT = 8080;
	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = htons(PORT);
	//把地址结构中的IP、端口 和 listen_fd(socket文件描述符)绑定在一起
	if(bind(listen_fd,(sockaddr*)&addr,sizeof(addr))<0){
		perror("bind");
		close(listen_fd);
		return 1;
	}
	//转为监听socket
	if(listen(listen_fd,SOMAXCONN)<0){
		perror("listen");
		close(listen_fd);
		return 1;
	}
	std::cout<<"threadpool http server listening on port "<<PORT<<std::endl;

	//创建4个工作线程 线程内部自动进入wait等待任务
	ThreadPool pool(4);
	//等待连接
	while(true)
	{
		//主线程等待新客户到来
		sockaddr_in client{};//存客户端的地址信息IP+端口
		socklen_t client_len = sizeof(client);
		//accept阻塞等待TCP三次握手完成,拿到客户端连接fd conn_fd
		int conn_fd = accept(listen_fd,(sockaddr*)&client,&client_len);
		if(conn_fd < 0){
			perror("accept");
			continue;
		}
		//封装任务送入线程池队列
		pool.enqueue([conn_fd]() {
			handle_client(conn_fd);
		});
	}
	
}
