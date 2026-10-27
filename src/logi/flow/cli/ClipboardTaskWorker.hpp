#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace logi::flow::cli {

// File I/O, compression and encryption run here, never on the tunnel reader.
// Tasks own immutable snapshots, and never access a socket or ClipboardSyncState.
class ClipboardTaskWorker {
public:
    struct Result {
        Bytes frame;
        std::string error;
    };
    using Task = std::function<Result()>;
    ClipboardTaskWorker();
    ~ClipboardTaskWorker();
    ClipboardTaskWorker(const ClipboardTaskWorker&) = delete;
    ClipboardTaskWorker& operator=(const ClipboardTaskWorker&) = delete;
    bool submit(Task task);
    std::vector<Result> takeCompleted();
    void cancel();

private:
    void run();
    std::mutex mutex_;
    std::condition_variable ready_;
    struct Job {
        std::uint64_t generation = 0;
        Task task;
    };
    std::deque<Job> pending_;
    std::vector<Result> completed_;
    std::uint64_t generation_ = 0;
    bool stopping_ = false;
    bool active_ = false;
    std::thread thread_;
};

} // namespace logi::flow::cli
