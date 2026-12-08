//  Copyright 2025 Yurun Zi
//  SPDX-License-Identifier: GPL-3.0-only
//  Additional permission under GPLv3 section 7 applies; see the LICENSE file.

#include "concurrency/thread_pool.hpp"

#include <algorithm>
#include <future>
#include <memory>
#include <mutex>
#include <vector>

#ifdef __APPLE__
#include <alcedo/metal/Metal.hpp>
#endif

namespace alcedo {
ThreadPool::ThreadPool(size_t thread_count) : stop_(false) {
  for (size_t i = 0; i < thread_count; ++i) {
    workers_.emplace_back(&ThreadPool::WorkerThread, this);
  }
}

ThreadPool::~ThreadPool() {
  {
    std::unique_lock<std::mutex> lock(mtx_);
    stop_ = true;
  }
  condition_.notify_all();
  for (std::thread& worker : workers_) {
    // Guard with joinable(): owners that called Shutdown() first have already
    // joined these workers (making them non-joinable). An unguarded join() on a
    // non-joinable thread throws std::system_error(_Not_joinable); since this
    // destructor is implicitly noexcept, that throw terminates the process.
    if (worker.joinable()) {
      worker.join();
    }
  }
}

void ThreadPool::Shutdown() {
  {
    std::unique_lock<std::mutex> lock(mtx_);
    stop_ = true;
    // Drop queued tasks that have not started yet. They capture state that may
    // be destroyed before this pool's owner; running them during teardown is
    // the use-after-free we are avoiding. In-flight tasks (already popped by a
    // worker) are unaffected and finish on their own.
    std::queue<std::function<void()>> empty;
    tasks_.swap(empty);
  }
  condition_.notify_all();
  for (std::thread& worker : workers_) {
    if (worker.joinable()) {
      worker.join();
    }
  }
}

void ThreadPool::Submit(std::function<void()> task) {
  {
    std::lock_guard<std::mutex> lock(mtx_);
    tasks_.push(task);
  }
  condition_.notify_one();
}

void ThreadPool::WorkerThread() {
  while (true) {
    std::function<void()> task;
    {
      std::unique_lock<std::mutex> lock(mtx_);
      condition_.wait(lock, [this] { return stop_ || !tasks_.empty(); });
      if (stop_ && tasks_.empty()) return;
      task = std::move(tasks_.front());
      tasks_.pop();
    }
#ifdef __APPLE__
    // The autoreleased Objective-C objects of a task (Metal, MoltenVK) are released at its end.
    auto autorelease_pool = NS::TransferPtr(NS::AutoreleasePool::alloc()->init());
#endif
    task();
  }
}

};  // namespace alcedo
