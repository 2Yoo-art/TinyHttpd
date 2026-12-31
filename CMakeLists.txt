#声明
cmake_minimum_required(VERSION 3.16)
#设置项目名称和语言
project(TinyHttpd LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)#要求使用C++17标准
set(CMAKE_CXX_STANDARD_REQUIRED ON)#C++17是硬性标准 不能自动降低标准
set(CMAKE_CXX_EXTENSIONS OFF)#关闭编译器非标准扩展 避免gcc特有语法

	#CMAKE_BUILD_TYPE代表构造类型 常见:Debug/Release
if(NOT CMAKE_BUILD_TYPE)
	#如果命令行没有手动指定构建类型 设定成Debug 自带-g调试信息，方便gdb
	set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)

#定义一个列表变量 放所有服务程序的名字 每个名字对应一份.cpp文件
set(SERVER_TARGETS
	echo_srv
	http_srv
	static_http_srv
	fork_static_http_srv
	static_epoll_srv
	threadpool_http
	epoll_threadpool_http
)

#foreach遍历循环上面列表里每一个目标名
foreach(target IN LISTS SERVER_TARGETS)
	#对每一项生成一个同名可执行文件,源码是同名.cpp
	add_executable(${target} ${target}.cpp)
	#判断编译器是gcc还是clang
	if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
		#给这个目标加上编译警告
										#PRIVATE只作用于程序本身,不会传给别的依赖
		target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
	endif()
endforeach()

#连接线程库
target_link_libraries(threadpool_http PRIVATE Threads::Threads)
target_link_libraries(epoll_threadpool_http PRIVATE Threads::Threads)

	#copy复制CMAKE_CURRENT_SOURCE_DIR:CMakeLists.txt文件夹下/www文件夹
file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/www"
	#DESTINATION目标位置
				#CMAKEC_CURRENT_BINARY_DIR:build构建输出文件夹
	DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
