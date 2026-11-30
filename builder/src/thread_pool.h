// Minimal thread pool with an exception-safe parallel_for and a byte-budget gate.
#pragma once
#include <atomic>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace cnxt {

class ThreadPool {
public:
    explicit ThreadPool(unsigned threads) {
        if (threads < 1) threads = 1;
        nthreads_ = threads;
        for (unsigned i = 1; i < threads; i++) workers_.emplace_back([this] { workerLoop(); });
    }
    ~ThreadPool() {
        {
            std::lock_guard<std::mutex> lk(m_);
            quit_ = true;
        }
        cv_.notify_all();
        for (auto& t : workers_) t.join();
    }
    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    unsigned size() const { return nthreads_; }

    // Runs fn(i) for i in [0, n) using all threads (including the caller). Blocks until all
    // indices are processed (or an exception occurred; remaining indices are then skipped) and
    // rethrows the first exception on the calling thread. Reentrancy from inside fn is not allowed.
    void parallelFor(size_t n, const std::function<void(size_t)>& fn) {
        if (n == 0) return;
        Job job;
        job.fn = &fn;
        job.n = n;
        {
            std::lock_guard<std::mutex> lk(m_);
            current_ = &job;
            generation_++;
        }
        cv_.notify_all();
        runJob(job);  // caller participates
        {
            std::unique_lock<std::mutex> lk(m_);
            done_cv_.wait(lk, [&] { return job.active == 0; });
            current_ = nullptr;
        }
        if (job.error) std::rethrow_exception(job.error);
    }

private:
    struct Job {
        const std::function<void(size_t)>* fn = nullptr;
        size_t n = 0;
        std::atomic<size_t> next{0};
        std::atomic<bool> cancelled{false};
        std::atomic<int> active{0};
        std::exception_ptr error;
        std::mutex em;
    };

    void runJob(Job& job) {
        job.active++;
        for (;;) {
            if (job.cancelled) break;
            size_t i = job.next++;
            if (i >= job.n) break;
            try {
                (*job.fn)(i);
            } catch (...) {
                std::lock_guard<std::mutex> lk(job.em);
                if (!job.error) job.error = std::current_exception();
                job.cancelled = true;
            }
        }
        if (--job.active == 0) {
            std::lock_guard<std::mutex> lk(m_);
            done_cv_.notify_all();
        }
    }

    void workerLoop() {
        uint64_t seen = 0;
        for (;;) {
            Job* job = nullptr;
            {
                std::unique_lock<std::mutex> lk(m_);
                cv_.wait(lk, [&] { return quit_ || (current_ && generation_ != seen); });
                if (quit_) return;
                seen = generation_;
                job = current_;
            }
            if (job) runJob(*job);
        }
    }

    unsigned nthreads_ = 1;
    std::vector<std::thread> workers_;
    std::mutex m_;
    std::condition_variable cv_, done_cv_;
    Job* current_ = nullptr;
    uint64_t generation_ = 0;
    bool quit_ = false;
};

// Byte-budget gate: acquire(bytes) blocks until enough budget is free. A request larger than the
// whole budget is admitted as soon as nothing else is in flight, so it can never deadlock.
class ByteBudget {
public:
    explicit ByteBudget(uint64_t budget) : budget_(budget) {}
    void acquire(uint64_t bytes) {
        std::unique_lock<std::mutex> lk(m_);
        cv_.wait(lk, [&] { return used_ + bytes <= budget_ || used_ == 0; });
        used_ += bytes;
    }
    void release(uint64_t bytes) {
        {
            std::lock_guard<std::mutex> lk(m_);
            used_ = bytes > used_ ? 0 : used_ - bytes;
        }
        cv_.notify_all();
    }
private:
    uint64_t budget_, used_ = 0;
    std::mutex m_;
    std::condition_variable cv_;
};

} // namespace cnxt
