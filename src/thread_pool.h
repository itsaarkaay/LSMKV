#pragma once
#include <vector>
#include <queue>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <functional>
#include <future>
#include <stdexcept>
#include <atomic>

// ─────────────────────────────────────────────────────────────────────────────
//  ThreadPool
//
//  A fixed-size pool of worker threads that drain a shared task queue.
//  OS concepts:
//   • Models the classic producer-consumer pattern with a mutex + CV
//   • Bounds CPU resource usage (no unbounded thread creation per request)
//   • submit() returns std::future so callers can synchronise or fire-and-forget
// ─────────────────────────────────────────────────────────────────────────────

class ThreadPool {
public:
    explicit ThreadPool(size_t num_threads);
    ~ThreadPool();

    // Submit a callable; returns a future for the result
    template<typename F, typename... Args>
    auto submit(F&& f, Args&&... args)
        -> std::future<typename std::invoke_result<F, Args...>::type>
    {
        using R = typename std::invoke_result<F, Args...>::type;
        auto task = std::make_shared<std::packaged_task<R()>>(
            std::bind(std::forward<F>(f), std::forward<Args>(args)...));
        std::future<R> fut = task->get_future();
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (stop_) throw std::runtime_error("ThreadPool is stopped");
            tasks_.push([task]{ (*task)(); });
        }
        cv_.notify_one();
        return fut;
    }

    size_t thread_count() const { return workers_.size(); }

private:
    std::vector<std::thread>          workers_;
    std::queue<std::function<void()>> tasks_;
    std::mutex                        mu_;
    std::condition_variable           cv_;
    bool                              stop_ = false;
};
