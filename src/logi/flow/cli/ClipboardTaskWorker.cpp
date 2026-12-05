#include "logi/flow/cli/ClipboardTaskWorker.hpp"

namespace logi::flow::cli {

ClipboardTaskWorker::ClipboardTaskWorker() : _thread([this](const std::stop_token& stopToken) { run(stopToken); }) {
}

ClipboardTaskWorker::~ClipboardTaskWorker() {
    {
        std::scoped_lock lock(_mutex);
        _pending.clear();
    }
    _thread.request_stop();
}

bool ClipboardTaskWorker::submit(Task task) {
    std::scoped_lock lock(_mutex);

    if (_thread.get_stop_token().stop_requested() || _pending.size() + _completed.size() + (_active ? 1 : 0) >= 8)
        return false;
    _pending.push_back({_generation, std::move(task)});
    _ready.notify_one();
    return true;
}

std::vector<ClipboardTaskWorker::Result> ClipboardTaskWorker::takeCompleted() {
    std::scoped_lock lock(_mutex);
    std::vector<Result> result;
    result.swap(_completed);
    return result;
}

void ClipboardTaskWorker::cancel() {
    std::scoped_lock lock(_mutex);
    ++_generation;
    _pending.clear();
    _completed.clear();
}

void ClipboardTaskWorker::run(const std::stop_token& stopToken) {
    for (;;) {
        Job job;
        {
            std::unique_lock lock(_mutex);
            _ready.wait(lock, stopToken, [this] { return !_pending.empty(); });
            if (stopToken.stop_requested())
                return;
            job = std::move(_pending.front());
            _pending.pop_front();
            _active = true;
        }
        Result result;
        try {
            result = job.task();
        } catch (...) {
            result.error = "clipboard preparation failed";
        }
        {
            std::scoped_lock lock(_mutex);
            _active = false;
            if (!stopToken.stop_requested() && job.generation == _generation)
                _completed.push_back(std::move(result));
        }
    }
}

}
