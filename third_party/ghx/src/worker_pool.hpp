#pragma once
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace ghx::detail {
// Single submitting thread. Callers bound outstanding futures and publish
// results in source order. Jobs own their inputs; no writer callbacks or
// shared stream access. Exceptions are delivered through packaged_task.
class WorkerPool {
    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<std::function<void()>> jobs_;
    std::vector<std::thread> threads_;
    bool stopping_=false;
    void stop(){
        {std::lock_guard<std::mutex> lock(mutex_);stopping_=true;}
        ready_.notify_all();
        for(auto& thread:threads_)if(thread.joinable())thread.join();
    }
public:
    explicit WorkerPool(unsigned count){
        if(count<1||count>4)throw std::runtime_error("worker pool count must be 1..4");
        try{
            threads_.reserve(count);
            for(unsigned i=0;i<count;++i)threads_.emplace_back([this](){
                for(;;){
                    std::function<void()> job;
                    {
                        std::unique_lock<std::mutex> lock(mutex_);
                        ready_.wait(lock,[this](){return stopping_||!jobs_.empty();});
                        if(jobs_.empty())return;
                        job=std::move(jobs_.front());jobs_.pop_front();
                    }
                    job();
                }
            });
        }catch(...){stop();throw;}
    }
    ~WorkerPool(){stop();}
    WorkerPool(const WorkerPool&)=delete;
    WorkerPool& operator=(const WorkerPool&)=delete;
    template<class F>
    auto submit(F&& fn)->std::future<std::invoke_result_t<F&>>{
        using Result=std::invoke_result_t<F&>;
        auto task=std::make_shared<std::packaged_task<Result()>>(std::forward<F>(fn));
        auto future=task->get_future();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if(stopping_||jobs_.size()>=threads_.size())throw std::runtime_error("worker queue exhausted");
            jobs_.emplace_back([task](){(*task)();});
        }
        ready_.notify_one();
        return future;
    }
};
}
