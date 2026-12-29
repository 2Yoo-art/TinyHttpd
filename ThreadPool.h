//防止同一个头文件被多次include造成重复定义
#ifndef THREADPOOL_H
#define THREADPOOL_H

#include <vector>
#include <queue>//任务队列,保存待执行任务
#include <thread>//C++标准线程
#include <mutex>//互斥锁,保护任务队列
#include <condition_variable>//条件变量
#include <functional>//包装任意无参可调用对象
#include <utility>//std::forward完美转发
#include <stdexcept>//抛出运行时异常

class ThreadPool 
{
	public:
		//explicit防止隐式转换 ThreadPool只能显式构造 stop_控制退出
		explicit ThreadPool(size_t thread_count) : stop_(false) {
			for(size_t i = 0;i < thread_count;++i)
			{
				//workers_创建线程
				workers_.emplace_back([this] {
					while(true) {
						std::function<void()> task;
						{
							std::unique_lock<std::mutex> lock(queue_mutex_);
							//当stop_ == true或者队列不为空才唤醒，否则阻塞等待任务
							cv_.wait(lock,[this]{
								return stop_ || !tasks_.empty();
							});

							//如果已经停止并且队列空,线程退出循环
							if(stop_ && tasks_.empty()) return;

							//把任务从队列移出来,删除队首任务
							task = std::move(tasks_.front());
							tasks_.pop();
						}
						//出锁范围之后task()任务执行时候不持有锁,别的线程可以继续入队
						task();
					}
				});
			}
		}

		//线程池不能拷贝
		ThreadPool(const ThreadPool&) = delete;
		ThreadPool& operator=(const ThreadPool&) = delete;

		//析构函数			
		~ThreadPool() {
			{
				//上锁,把stop_置为true
				std::lock_guard<std::mutex> lock(queue_mutex_);
				stop_ = true;
			}
			//lock_guard唤醒所有wait的工作线程
			cv_.notify_all();
			for(std::thread& w : workers_){
				//join主线程等待每一条工作线程正常退出,等全部做完销毁,避免成为孤儿
				if (w.joinable()) w.join();
			}
		}

		//模板+std::forward<F>实现完美转发
		template <class F>
		void enqueue(F&& f) {
			{
				//局部作用域+lock_guard自动上锁,出大括号自动解锁
					//保护任务队列,防止多线程同时改队列
				std::lock_guard<std::mutex> lock(queue_mutex_);
				//如果线程池标记停止,拒绝加入新任务,抛异常
				if (stop_) throw std::runtime_error("enqueue on stopped ThreadPool");
				//emplace在队列里构造这个任务
				tasks_.emplace(std::forward<F>(f));
			}
			//唤醒一个等待中的工作线程
			cv_.notify_one();
		}

private:
	std::vector<std::thread> workers_;//所有工作线程
	std::queue<std::function<void()>> tasks_;//任务队列
	std::mutex queue_mutex_;//保护队列的互斥锁
	std::condition_variable cv_;//条件变量,实现线程间相互通知
	bool stop_;//停止标识
};

#endif
