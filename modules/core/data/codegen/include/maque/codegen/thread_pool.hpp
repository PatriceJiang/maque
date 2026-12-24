#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace maque::codegen {

// Lightweight, zero-global-state reusable thread pool with lock-free atomic work stealing.
// Allows load_schema(), generate_all(), and write_generated_files() to share one set of
// OS worker threads across the whole pipeline without creating/destroying threads per phase.
class ThreadPool {
public:
    // jobs == 0 -> auto-select min(hardware_concurrency, 8); jobs == 1 -> inline execution (no threads).
    explicit ThreadPool(unsigned jobs = 0);
    ~ThreadPool();

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    unsigned worker_count() const noexcept { return worker_count_; }

    // Execute fn(i) for i in [0, count). The calling thread also participates as a worker.
    // Exception-free: callers report per-item errors via result slots or shared error state.
    void parallel_for(size_t count, const std::function<void(size_t)>& fn);

private:
    void worker_loop();

    unsigned worker_count_ = 1;
    std::vector<std::thread> workers_;

    std::mutex mtx_;
    std::condition_variable cv_work_;
    std::condition_variable cv_done_;
    bool stop_ = false;
    uint64_t generation_ = 0;
    size_t task_count_ = 0;
    size_t active_workers_ = 0;
    const std::function<void(size_t)>* current_fn_ = nullptr;
    std::atomic<size_t> next_index_{0};
};

// Resolve effective worker count from requested jobs (0 = auto).
unsigned resolve_jobs(unsigned jobs) noexcept;

} // namespace maque::codegen
