#include "maque/codegen/thread_pool.hpp"

#include <algorithm>

namespace maque::codegen {

unsigned resolve_jobs(unsigned jobs) noexcept {
    if (jobs > 0) return jobs;
    unsigned hw = std::thread::hardware_concurrency();
    return hw > 0 ? std::min(hw, 8u) : 4u;
}

ThreadPool::ThreadPool(unsigned jobs) {
    worker_count_ = resolve_jobs(jobs);
    if (worker_count_ <= 1) {
        worker_count_ = 1;
        return;
    }
    // Calling thread participates as 1 worker, so spawn (worker_count_ - 1) background threads.
    workers_.reserve(worker_count_ - 1);
    for (unsigned i = 1; i < worker_count_; ++i) {
        workers_.emplace_back(&ThreadPool::worker_loop, this);
    }
}

ThreadPool::~ThreadPool() {
    if (workers_.empty()) return;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        stop_ = true;
    }
    cv_work_.notify_all();
    for (auto& w : workers_) {
        if (w.joinable()) w.join();
    }
}

void ThreadPool::worker_loop() {
    uint64_t seen_gen = 0;
    while (true) {
        const std::function<void(size_t)>* fn = nullptr;
        size_t count = 0;
        {
            std::unique_lock<std::mutex> lock(mtx_);
            cv_work_.wait(lock, [&] { return stop_ || generation_ != seen_gen; });
            if (stop_) return;
            seen_gen = generation_;
            fn = current_fn_;
            count = task_count_;
        }

        while (true) {
            size_t idx = next_index_.fetch_add(1, std::memory_order_relaxed);
            if (idx >= count) break;
            (*fn)(idx);
        }

        {
            std::lock_guard<std::mutex> lock(mtx_);
            if (--active_workers_ == 0) {
                cv_done_.notify_one();
            }
        }
    }
}

void ThreadPool::parallel_for(size_t count, const std::function<void(size_t)>& fn) {
    if (count == 0) return;
    if (count == 1 || workers_.empty()) {
        for (size_t i = 0; i < count; ++i) fn(i);
        return;
    }

    next_index_.store(0, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(mtx_);
        current_fn_ = &fn;
        task_count_ = count;
        active_workers_ = workers_.size();
        ++generation_;
    }
    cv_work_.notify_all();

    // Main thread participates in stealing work immediately.
    while (true) {
        size_t idx = next_index_.fetch_add(1, std::memory_order_relaxed);
        if (idx >= count) break;
        fn(idx);
    }

    {
        std::unique_lock<std::mutex> lock(mtx_);
        cv_done_.wait(lock, [&] { return active_workers_ == 0; });
        current_fn_ = nullptr;
    }
}

} // namespace maque::codegen
