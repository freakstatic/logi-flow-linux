#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <stop_token>
#include <thread>
#include <vector>

namespace logi::flow::cli {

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
    void run(const std::stop_token& stopToken);
    std::mutex _mutex;
    std::condition_variable_any _ready;
    struct Job {
        std::uint64_t generation = 0;
        Task task;
    };
    std::deque<Job> _pending;
    std::vector<Result> _completed;
    std::uint64_t _generation = 0;
    bool _active = false;
    std::jthread _thread;
};

}
