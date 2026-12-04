#include "logi/flow/cli/ClipboardTaskWorker.hpp"

#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;
using logi::flow::cli::ClipboardTaskWorker;

static void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

int main() {
    try {
        ClipboardTaskWorker worker;
        std::promise<void> entered, release;
        auto released = release.get_future().share();
        require(worker.submit([&] {
            entered.set_value();
            released.wait_for(3s);
            return ClipboardTaskWorker::Result{"obsolete-key-frame", {}};
        }),
                "first submit rejected");
        // A blocked source read/compression task cannot block the caller/reader.
        require(entered.get_future().wait_for(2s) == std::future_status::ready, "worker not running");
        for (int i = 0; i < 7; ++i)
            require(worker.submit([] { return ClipboardTaskWorker::Result{"queued", {}}; }), "queue too small");
        require(!worker.submit([] { return ClipboardTaskWorker::Result{}; }), "unbounded worker queue");
        worker.cancel();
        std::promise<void> nextEntered;
        require(worker.submit([&] {
            nextEntered.set_value();
            return ClipboardTaskWorker::Result{"new-session-frame", {}};
        }),
                "cancel did not clear pending jobs");
        release.set_value();
        require(nextEntered.get_future().wait_for(2s) == std::future_status::ready, "worker did not resume");
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        std::vector<ClipboardTaskWorker::Result> completed;
        while (completed.empty() && std::chrono::steady_clock::now() < deadline) {
            completed = worker.takeCompleted();
            std::this_thread::yield();
        }
        require(completed.size() == 1 && completed[0].frame == "new-session-frame", "stale session result survived");
        require(worker.submit([]() -> ClipboardTaskWorker::Result { throw std::runtime_error("sensitive source"); }),
                "exception task rejected");
        completed.clear();
        while (completed.empty() && std::chrono::steady_clock::now() < deadline) {
            completed = worker.takeCompleted();
            std::this_thread::yield();
        }
        require(completed.size() == 1 && completed[0].error == "clipboard preparation failed",
                "worker exception leaked or was dropped");
        std::cout << "clipboard task worker tests passed\n";
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
