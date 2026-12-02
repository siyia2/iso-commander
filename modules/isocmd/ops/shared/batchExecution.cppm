// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.ops.shared.batchExecution;

import std;
import isocmd.threadpool.threadpool;

export extern "C++" {
// Synchronous worker group: callers retain scheduling and cancellation policy.
class BatchExecution {
    ThreadPool& pool;
    std::vector<std::future<void>> futures;
public:
    BatchExecution(ThreadPool& pool, std::size_t count) : pool(pool) { futures.reserve(count); }
    BatchExecution(const BatchExecution&) = delete;
    BatchExecution& operator=(const BatchExecution&) = delete;
    template<class F> void submit(F&& worker) {
        futures.emplace_back(pool.enqueue(std::forward<F>(worker)));
    }
    void wait() noexcept {
        for (auto& future : futures) if (future.valid()) future.wait();
    }
    ~BatchExecution() { wait(); }
};
}
