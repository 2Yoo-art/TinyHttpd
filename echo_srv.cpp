#include <iostream>
#include <cstring>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <stdio.h>
#include <arpa/inet.h>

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

	while(true)
	{
		sockaddr_in client{};//IPv4用来存放客户端地址信息
		//socklen_t无符号整数，存放socket地址结构长度
		socklen_t client_len = sizeof(client);//结构体大小
					//阻断等待新连接，成功返回客户端连接fd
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
	
		char buf[1024];//缓冲区，用来存socket读到的数据
		while(true)
		{
			//有符号整型
				//recv从TCP连接读数据
				//conn_fd从哪里读 buf读到的数据 sizeof最多读多少 0默认标志普通阻塞读
			ssize_t n = recv(conn_fd,buf,sizeof(buf),0);
			//n>0成功读到n个字节 n==0对端正常关闭连接 n<0出错
			if(n > 0){
				ssize_t sent = 0;//成功发出去的字节数
				while(sent < n){
							  //send通过socket向外发送数据
							  	//连接fd 要发送数据的起始地址 剩下多少字节要发送 0普通发送
									//MSG_NOSIGNAL失败后不会杀死进程
					ssize_t k = send(conn_fd,buf+sent,n-sent,MSG_NOSIGNAL);
					if(k <= 0){
						perror("send");
						break;
					}
					sent += k;
				}
			} else if (n == 0){//客户端正常关闭
				std::cout<<"client disconnected\n";
				break;
			} else{
				perror("recv");
				break;
			}
		}
		close(conn_fd);
	}
	close(listen_fd);

	return 0;
}
