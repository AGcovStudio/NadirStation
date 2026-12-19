#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace nadirstation {

// Persistent single-task background worker (replaces per-block std::async(std::launch::async)).
class SingleWorker {
public:
    SingleWorker() : thread_([this] { loop(); }) {}
    ~SingleWorker() {
        wait();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        cv_.notify_one();
        if (thread_.joinable()) thread_.join();
    }
    SingleWorker(const SingleWorker&) = delete;
    SingleWorker& operator=(const SingleWorker&) = delete;

    template <typename Fn>
    void submit(Fn&& fn) {
        wait();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            task_ = std::forward<Fn>(fn);
            busy_ = true;
        }
        cv_.notify_one();
    }

    void wait() {
        std::unique_lock<std::mutex> lock(mutex_);
        doneCv_.wait(lock, [this] { return !busy_; });
    }

private:
    void loop() {
        for (;;) {
            std::function<void()> fn;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return stop_ || busy_; });
                if (stop_ && !busy_) break;
                fn = std::move(task_);
            }
            if (fn) fn();
            {
                std::lock_guard<std::mutex> lock(mutex_);
                task_ = {};
                busy_ = false;
            }
            doneCv_.notify_all();
        }
    }

    std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable doneCv_;
    std::function<void()> task_;
    bool busy_ = false;
    bool stop_ = false;
    std::thread thread_;
};

// Persistent fork-join pool for short per-frame parallel batches (e.g. S-VISSR soft sectors).
class ForkJoinPool {
public:
    explicit ForkJoinPool(int maxWorkers = 7) {
        const unsigned hw = std::thread::hardware_concurrency();
        const int n = std::clamp(hw > 1 ? static_cast<int>(hw) - 1 : 0, 0, maxWorkers);
        workers_.reserve(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) {
            workers_.emplace_back([this] { workerLoop(); });
        }
    }
    ~ForkJoinPool() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        cv_.notify_all();
        for (auto& t : workers_) {
            if (t.joinable()) t.join();
        }
    }
    ForkJoinPool(const ForkJoinPool&) = delete;
    ForkJoinPool& operator=(const ForkJoinPool&) = delete;

    bool hasWorkers() const { return !workers_.empty(); }

    template <typename Fn>
    void parallelFor(int count, Fn&& fn) {
        if (count <= 0) return;
        if (count == 1 || workers_.empty()) {
            for (int i = 0; i < count; ++i) fn(i);
            return;
        }
        std::unique_lock<std::mutex> runLock(runMutex_);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            activeFn_ = &fn;
            trampoline_ = [](void* ctx, int idx) { (*static_cast<Fn*>(ctx))(idx); };
            total_ = count;
            nextIdx_.store(0, std::memory_order_relaxed);
            remaining_.store(count, std::memory_order_relaxed);
            ++epoch_;
        }
        cv_.notify_all();
        for (;;) {
            const int i = nextIdx_.fetch_add(1, std::memory_order_relaxed);
            if (i >= count) break;
            fn(i);
            if (remaining_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                std::lock_guard<std::mutex> lock(mutex_);
                doneCv_.notify_all();
            }
        }
        {
            std::unique_lock<std::mutex> lock(mutex_);
            doneCv_.wait(lock, [this] { return remaining_.load(std::memory_order_acquire) == 0; });
            activeFn_ = nullptr;
            trampoline_ = nullptr;
            total_ = 0;
        }
    }

private:
    void workerLoop() {
        std::uint64_t seenEpoch = 0;
        for (;;) {
            void* fnPtr = nullptr;
            void (*tramp)(void*, int) = nullptr;
            int total = 0;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this, seenEpoch] { return stop_ || epoch_ != seenEpoch; });
                if (stop_) break;
                seenEpoch = epoch_;
                fnPtr = activeFn_;
                tramp = trampoline_;
                total = total_;
            }
            if (!fnPtr || !tramp || total <= 0) continue;
            for (;;) {
                const int i = nextIdx_.fetch_add(1, std::memory_order_relaxed);
                if (i >= total) break;
                tramp(fnPtr, i);
                if (remaining_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    doneCv_.notify_all();
                }
            }
        }
    }

    std::mutex runMutex_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable doneCv_;
    std::vector<std::thread> workers_;
    void* activeFn_ = nullptr;
    void (*trampoline_)(void*, int) = nullptr;
    int total_ = 0;
    std::atomic<int> nextIdx_{0};
    std::atomic<int> remaining_{0};
    std::uint64_t epoch_ = 0;
    bool stop_ = false;
};

}  // namespace nadirstation
