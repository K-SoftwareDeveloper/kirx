#pragma once

#include "kirx/arena.hpp"
#include "kirx/panic.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <deque>
#include <functional>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace kirx::rt {

class JobSystem {
    struct Job {
        JobSystem* owner = nullptr;
        std::function<void()> body;
        std::vector<std::shared_ptr<Job>> successors;
        std::size_t pending = 0;
        bool done = false;
    };

public:
    using Handle = std::shared_ptr<Job>;

    explicit JobSystem(std::size_t count) : queues_(std::max<std::size_t>(1, count)) {
        workers_.reserve(queues_.size());
        for (std::size_t i = 0; i < queues_.size(); ++i) {
            workers_.emplace_back([this, i] { worker(i); });
        }
    }

    ~JobSystem() {
        {
            std::unique_lock lock{mutex_};
            changed_.wait(lock, [this] { return outstanding_ == 0; });
            stopping_ = true;
        }
        changed_.notify_all();
        for (auto& thread : workers_) {
            thread.join();
        }
    }

    [[nodiscard]] std::size_t thread_count() const noexcept { return queues_.size(); }

    // このプールのワーカー上でのみ有効。確保した領域はジョブ内で返却する。
    [[nodiscard]] detail::FrameArena* worker_arena() const noexcept {
        return current_ == this ? arena_ : nullptr;
    }

    Handle submit(std::function<void()> body, std::initializer_list<Handle> deps = {}) {
        auto job = std::make_shared<Job>();
        job->owner = this;
        job->body = std::move(body);
        std::unique_lock lock{mutex_};
        for (const auto& dep : deps) {
            validate(dep);
            if (!dep->done) {
                dep->successors.push_back(job);
                ++job->pending;
            }
        }
        ++outstanding_;
        if (job->pending == 0) {
            enqueue(job);
            lock.unlock();
            changed_.notify_all();
        }
        return job;
    }

    void wait(Handle job) {
        validate(job);
        std::unique_lock lock{mutex_};
        if (current_ != this) {
            changed_.wait(lock, [&] { return job->done; });
            return;
        }
        if (active_ == job.get()) {
            panic(KIRX_MSG("自分自身のジョブは待機できない", "cannot wait for the current job"));
        }
        while (!job->done) {
            if (ready_ != 0) {
                auto next = take(index_);
                lock.unlock();
                execute(std::move(next));
                lock.lock();
            } else {
                changed_.wait(lock);
            }
        }
    }

    template <typename F>
    void parallel_for(std::size_t count, F&& body) {
        if (count == 0) {
            return;
        }
        const auto chunks = std::min(count, thread_count() * 4);
        const auto width = 1 + (count - 1) / chunks;
        std::vector<Handle> jobs;
        jobs.reserve(chunks);
        for (std::size_t first = 0; first < count;) {
            const auto last = first + std::min(width, count - first);
            jobs.push_back(submit([first, last, &body] {
                for (auto i = first; i < last; ++i) {
                    body(i);
                }
            }));
            first = last;
        }
        for (const auto& job : jobs) {
            wait(job);
        }
    }

private:
    void enqueue(const Handle& job) {
        const auto target = current_ == this ? index_ : next_++ % queues_.size();
        queues_[target].push_back(job);
        ++ready_;
    }

    Handle take(std::size_t index) {
        for (std::size_t n = 0; n < queues_.size(); ++n) {
            auto& q = queues_[(index + n) % queues_.size()];
            if (q.empty()) {
                continue;
            }
            auto job = std::move(n == 0 ? q.back() : q.front());
            if (n == 0) {
                q.pop_back();
            } else {
                q.pop_front();
            }
            --ready_;
            return job;
        }
        std::abort();
    }

    void validate(const Handle& job) const {
        if (!job || job->owner != this) {
            panic(KIRX_MSG("無効なジョブ", "invalid job handle"));
        }
    }

    void execute(Handle job) {
        auto* previous = std::exchange(active_, job.get());
        job->body();
        job->body = {};
        active_ = previous;
        if (!previous) {
            static_cast<void>(arena_->reset());
        }
        {
            const std::scoped_lock lock{mutex_};
            job->done = true;
            --outstanding_;
            for (const auto& successor : job->successors) {
                if (--successor->pending == 0) {
                    enqueue(successor);
                }
            }
            job->successors.clear();
        }
        changed_.notify_all();
    }

    void worker(std::size_t index) {
        detail::FrameArena arena{64 * 1024};
        current_ = this;
        index_ = index;
        arena_ = &arena;
        for (;;) {
            std::unique_lock lock{mutex_};
            changed_.wait(lock, [this] { return stopping_ || ready_ != 0; });
            if (stopping_) {
                arena_ = nullptr;
                current_ = nullptr;
                return;
            }
            auto job = take(index);
            lock.unlock();
            execute(std::move(job));
        }
    }

    inline static thread_local JobSystem* current_ = nullptr;
    inline static thread_local std::size_t index_ = 0;
    inline static thread_local Job* active_ = nullptr;
    inline static thread_local detail::FrameArena* arena_ = nullptr;

    std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<std::deque<Handle>> queues_;
    std::vector<std::thread> workers_;
    std::size_t next_ = 0;
    std::size_t ready_ = 0;
    std::size_t outstanding_ = 0;
    bool stopping_ = false;
};

} // namespace kirx::rt
