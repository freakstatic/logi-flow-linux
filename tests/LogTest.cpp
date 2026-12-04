#include "core/Log.hpp"

#include <iomanip>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

struct Capture {
    std::ostringstream output;
    std::streambuf* previous = std::cerr.rdbuf(output.rdbuf());
    logi::log::Level previousLevel = logi::log::level();
    ~Capture() {
        std::cerr.rdbuf(previous);
        logi::log::setLevel(previousLevel);
    }
};

struct Observed {
    bool& streamed;
};
std::ostream& operator<<(std::ostream& stream, Observed value) {
    value.streamed = true;
    return stream << "observed";
}

void testTypedRecords() {
    Capture capture;
    logi::log::setLevel(logi::log::Level::Trace);
    logi::log::trace("trace");
    logi::log::debug("debug");
    logi::log::info("value=", 42u, " percent=100% string=", std::string_view{"slice"});
    logi::log::warn(std::hex, 255);
    logi::log::error("decimal=", 255);
    logi::log::log(logi::log::Level::Info, std::string_view{"a\0b", 3});
    const auto expected = std::string("[TRACE] trace\n[DEBUG] debug\n") +
                          "[INFO] value=42 percent=100% string=slice\n[WARN] ff\n[ERROR] decimal=255\n[INFO] " +
                          std::string("a\0b\n", 4);
    require(capture.output.str() == expected, "typed records changed tags, values, percent literals or byte lengths");
}

void testThreshold() {
    Capture capture;
    bool streamed = false;
    logi::log::setLevel(logi::log::Level::Warn);
    logi::log::info(Observed{streamed});
    require(!streamed && capture.output.str().empty(), "filtered record was formatted or emitted");
    logi::log::warn(Observed{streamed});
    require(streamed && capture.output.str() == "[WARN] observed\n", "runtime threshold dropped a warning");
    logi::log::setLevel(logi::log::Level::Off);
    logi::log::error("suppressed");
    require(capture.output.str() == "[WARN] observed\n", "Off threshold emitted a record");
}

void testConcurrentRecords() {
    Capture capture;
    logi::log::setLevel(logi::log::Level::Info);
    std::vector<std::jthread> workers;
    for (int worker = 0; worker < 4; ++worker)
        workers.emplace_back([worker] {
            for (int record = 0; record < 64; ++record)
                logi::log::info("worker=", worker, " record=", record);
        });
    workers.clear();  // jthread joins before reading/restoring the captured stream.
    std::set<std::string> expected;
    for (int worker = 0; worker < 4; ++worker)
        for (int record = 0; record < 64; ++record)
            expected.insert("[INFO] worker=" + std::to_string(worker) + " record=" + std::to_string(record));
    std::istringstream input(capture.output.str());
    std::string line;
    while (std::getline(input, line))
        require(expected.erase(line) == 1, "concurrent records interleaved or duplicated");
    require(expected.empty(), "concurrent records were lost");
}
}  // namespace

int main() {
    try {
        testTypedRecords();
        testThreshold();
        testConcurrentRecords();
    } catch (const std::exception& error) {
        std::cerr << "logging regression: " << error.what() << '\n';
        return 1;
    }
}
