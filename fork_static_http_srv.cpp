#include <iostream>
#include <cstring>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <stdio.h>
#include <arpa/inet.h>
#include <string>
#include <sstream>
#include <unordered_map>
#include <fstream>
#include <cctype>
#include <csignal>
#include <sys/wait.h>


//把HTTP请求装在一起
struct HttpRequest {
	std::string method;//GET、POST请求方法
	std::string target;//请求路径/
	std::string version;//HTTP/1.1
	std::unordered_map<std::string,std::string> headers;//所有请求头
};

//根据扩展名返回content_type数据类型
std::string get_content_type(const std::string& path)
{
	//rfind从后向前找.的下标
	auto dot = path.rfind('.');
								//application/octet-stream表示二进制流，浏览器默认下载
	if(dot == std::string::npos) return "application/octet-stream";

	//从这个点开始截取拿到后缀
	std::string ext = path.substr(dot);
	for(char& c : ext){
							//tolower大写转小写,参数必须为unsigned char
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

//二进制读文件
bool read_file(const std::string& path,std::string& content)
{
	//ifstream输入文件流 path文件路径字符串 std::ios::binary以二进制模式打开
	std::ifstream in(path,std::ios::binary);
	if(!in)return false;

	//ostringstream输出字符串流
	std::ostringstream ss;
	//rdbuf拿到文件流内部缓冲指针
	//把文件读进ss
	ss << in.rdbuf();
	//把流里的字符串赋值给content
	content = ss.str();
	return true;
}


//从socket把HTTP请求读到string raw
bool read_request(int conn_fd,std::string& raw)
{
	char buf[1024];
	//持续接收数据直到\r\n\r\n(HTTP请求头结束标记)
		//find找到返回下标 没找到返回size_t == npos继续循环
	while(raw.find("\r\n\r\n") == std::string::npos){
		ssize_t n = recv(conn_fd,buf,sizeof(buf),0);
		if(n <= 0) return false;
			//append末尾追加
		raw.append(buf,static_cast<size_t>(n));
		//累计数据超过1MB认定为恶意超长请求
		if(raw.size()>1024*1024)return false;
	}
	return true;
}

//拼一个完整的HTTP响应
std::string make_response(int code,const std::string& reason,
							const std::string& type,const std::string& body)
{
	std::string res = "HTTP/1.1 " + std::to_string(code) + " " + reason + "\r\n";
	res += "Content-Type: " + type + "\r\n";
	res += "Content-Length: " + std::to_string(body.size()) + "\r\n";
	res += "Connection: close\r\n\r\n";
	res += body;
	
	return res;
}

//去掉末尾\r
void strip_cr(std::string& s)
{
	if(!s.empty() && s.back() == '\r'){
		s.pop_back();
	}
}

//解析原始请求字符
	//getline把包装成istringstream的iss一次拿一行读
	//先拿第一行请求行，校验格式是否符合，同时存进结构体成员
	//循环解析请求头，存进无序哈希表 
bool parse_request(const std::string& raw,HttpRequest& req)
{
	std::istringstream iss(raw);
	std::string line;

	if(!std::getline(iss,line)) return false;
	strip_cr(line);

	//读请求行
	std::istringstream rl(line);
	//如果没有按顺序读到请求方法/目标路径/HTTP版本
	//同时把这个值赋给HttpRequset成员变量
	if(!(rl>>req.method>>req.target>>req.version)) return false;

	//拆分请求头
	while(std::getline(iss,line))
	{
		strip_cr(line);
		if(line.empty()) break;

		//HTTP规范是Key:Value 如果没找到:不解析这一行
		auto pos = line.find(':');
		if(pos == std::string::npos) continue;

		//根据:位置划分开，用substr截取一段子串的函数
		std::string key = line.substr(0,pos);
		std::string value = line.substr(pos+1);
		//如果value不是空，并且第一个字符是' '，删掉一个字符
		if(!value.empty() && value.front() == ' ')value.erase(0,1);

		//存到这个结构体的无序哈希表里面，方便后面req.headers[]或者find查找
		req.headers[key] = value;
	}
	return true;
}

//给服务器发送HTTP响应报文
bool send_all(int fd,const std::string& data)
{
	size_t sent = 0;
	while(sent < data.size())
	{
		//send返回这次发送的字节数量
			//send参数 sockfd,socket的文件描述符，往这个连接发
				//要发送数据的起始地址 希望发送字节数 标志位
		ssize_t k = send(fd,data.data()+sent,data.size()-sent,MSG_NOSIGNAL);
		if(k <= 0){
			return false;
		}
		//send返回有符号整数，这里用显式转换成无符号整数
		sent += static_cast<size_t>(k);
	}
	return true;
}

//处理客户端连接
void handle_client(int conn_fd)
{
	//在父进程里面写continue的 读请求失败/解析失败 在这里改成return
	std::string raw;
	if(!read_request(conn_fd,raw)){
		std::cerr<<"failed to read request\n";
		close(conn_fd);
		return;
	}

	HttpRequest req;
	if(!parse_request(raw,req)){
		std::cerr<<"bad request\n";
		close(conn_fd);
		return;
	}
	
	//请求日志
	std::cout<<req.method<<" "<<req.target<<" "<<req.version<<"\n";
	for(const auto& [key,value] : req.headers)
	{
		std::cout<<" "<<key<<":"<<value<<"\n";
	}

	std::string target = req.target;//请求路径
	//截断url的查询参数，只保留路径部分
	auto qpos = target.find('?');
									//resize保留string有效长度
	if(qpos != std::string::npos) target.resize(qpos);

	//先给默认变量
		//body响应体，给浏览器展示的内容 content_type数据类型
	std::string body,content_type;
	int status = 200;//状态码
	std::string reason = "OK";//状态描述短语

	//防路径穿越，如果想跑到www文件夹外读取，返回404
	if(target.find("..") != std::string::npos){
		status = 400;
		reason = "Bad Request";
		body = "<h1>400 Bad Request</h1>";
		content_type = "text/html; charset=utf-8";
	}else {
	//没有穿透的情况
		//访问根路径，自动切换成/index.html
		if(target == "/") target = "/index.html";
		std::string file_path = "www" + target;//拼接本地路径
		//读取路径文件数据进body
		if(read_file(file_path,body)){
			content_type = get_content_type(file_path);
		}else{
			status = 404;
			reason = "Not Found";
			body = "<h1>404 Not Found</h1>";
			content_type = "text/html; charset=utf-8";
		}
	}

	std::string response = make_response(status,reason,content_type,body);
	if(!send_all(conn_fd,response)){
		perror("send");
	}
	close(conn_fd);
}



int main()
{
	//监听端口8080
	const int PORT = 8080;

	//socket创建文件描述符 AF_INET地址族IPv4 SOCK_STREAM套接字类型TCP 0自动选择合适协议
	int listen_fd = socket(AF_INET,SOCK_STREAM,0);
	//socket失败返回-1
	if(listen_fd < 0){
		perror("error: ");
		return 1;
	}

	//打开地址复用，服务器重启可以绑定同一个端口
	int opt = 1;
					   //SOL_SOCKET代表在socket这一层设置选项，不是TCP、IP层
					  			//&opt传1表示开启这个功能 0是关闭
					  								//告诉内核这个参数占多少字节
	setsockopt(listen_fd,SOL_SOCKET,SO_REUSEADDR,&opt,sizeof(opt));

	//组装一个本机全部网卡+指定端口的IPv4地址 给bind使用
	//绑定地址和端口
	sockaddr_in addr{};//IPv4专用地址结构体 {}初始化成员清零
	addr.sin_family = AF_INET;//固定地址族IPv4
	addr.sin_addr.s_addr = htonl(INADDR_ANY);//绑定本机所有网卡(0.0.0.0)
	addr.sin_port = htons(PORT);//htons端口号转大端 网络协议统一要求大端

	//bind把刚建好的socket文件描述符和一个地址(IP+端口)绑定
					//&addr:sockaddr_in地址结构体 强制转成sockaddr*通用地址类型
									//告诉内核这个地址结构体大小
	if(bind(listen_fd,(sockaddr*)&addr,sizeof(addr))<0){
		//成功返回0,失败返回-1
		perror("bind");
		close(listen_fd);
		return 1;
	}

	//开始监听
		//把一个已经bind好的socket标记成被动监听套接字,告诉内核这个socket等着别人连接我
						//SOMAXCONN内核允许连接队列的最大长度
	if(listen(listen_fd,SOMAXCONN)<0){
		perror("listen");
		close(listen_fd);
		return 1;
	}

	//表示服务器已经在端口上接听
	std::cout<<"echo server listening on port "<<PORT<<std::endl;

	//表示子进程结束之后父进程不要接收SIG_CHLD信号，自动回收子进程避免僵尸进程
	std::signal(SIGCHLD,SIG_IGN);

	while(true)
	{
		sockaddr_in client{};//IPv4用来存放客户端地址信息
		//socklen_t无符号整数，存放socket地址结构长度
		socklen_t client_len = sizeof(client);//结构体大小
					//阻断等待新连接，成功返回客户端连接fd
					//accept用来从监听队列取出一条新TCP连接
		int conn_fd = accept(listen_fd,(sockaddr*)&client,&client_len);
		if(conn_fd < 0){
			perror("accept");
			continue;
		}

		//INET_ADDRSTRLEN代表IPv4字符串最大长度
		char ip[INET_ADDRSTRLEN];
		//inet_ntop把网络数组转化成字符串形式
			//&client.sin_addr指向二进制IP ip输出缓冲区 size缓冲区大小
		inet_ntop(AF_INET,&client.sin_addr,ip,sizeof(ip));
												//client.sin_port保存客户端端口
												//ntohs转成主机序
		std::cout<<"client connected: "<<ip<<":"<<ntohs(client.sin_port)<<std::endl;

		//创建子进程
		pid_t pid = fork();
			//失败关闭客户端连接
		if(pid < 0){
			perror("fork");
			close(conn_fd);
			continue;
		}
		if(pid == 0){
			//关闭子进程监听
			close(listen_fd);
				//子进程处理服务器请求
			handle_client(conn_fd);
				//cout.flush()强制把cout缓冲区内容刷到终端上
			std::cout.flush();
			_exit(0);
		}
		//关闭自己的连接fd，去accpet下一个
		close(conn_fd);
	}
	close(listen_fd);

	return 0;
}
