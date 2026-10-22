#include "logi/flow/cli/ClipboardTaskWorker.hpp"

namespace logi::flow::cli {

ClipboardTaskWorker::ClipboardTaskWorker() : thread_([this] { run(); }) {}

ClipboardTaskWorker::~ClipboardTaskWorker() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        pending_.clear();
    }
    ready_.notify_one();
    thread_.join();
}

bool ClipboardTaskWorker::submit(Task task) {
    std::lock_guard lock(mutex_);
    // Completed frames also consume the budget: a stalled socket cannot create
    // an unbounded background backlog. Each file task reads at most 8 MiB.
    if (stopping_ || pending_.size() + completed_.size() + (active_ ? 1 : 0) >= 8)
        return false;
    pending_.push_back({generation_, std::move(task)});
    ready_.notify_one();
    return true;
}

std::vector<ClipboardTaskWorker::Result> ClipboardTaskWorker::takeCompleted() {
    std::lock_guard lock(mutex_);
    std::vector<Result> result;
    result.swap(completed_);
    return result;
}

void ClipboardTaskWorker::cancel() {
    std::lock_guard lock(mutex_);
    ++generation_;
    pending_.clear();
    completed_.clear();
}

void ClipboardTaskWorker::run() {
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex_);
            ready_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
            if (stopping_)
                return;
            job = std::move(pending_.front());
            pending_.pop_front();
            active_ = true;
        }
        Result result;
        try {
            result = job.task();
        } catch (...) {
            result.error = "clipboard preparation failed";
        }
        {
            std::lock_guard lock(mutex_);
            active_ = false;
            if (!stopping_ && job.generation == generation_)
                completed_.push_back(std::move(result));
        }
    }
}

} // namespace logi::flow::cli
