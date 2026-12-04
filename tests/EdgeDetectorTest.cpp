#include "logi/flow/ui/EdgeDetector.hpp"

#include <QApplication>
#include <QCoreApplication>

#include <fcntl.h>
#include <linux/input.h>
#include <sys/resource.h>
#include <unistd.h>

#include <chrono>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>

namespace logi::flow::ui {

// Inject a private nonblocking pipe, never discover or open host input devices.
struct EdgeDetectorTestAccess {
    static int attachPipe(EdgeDetector& detector) {
        int descriptors[2]{};
        if (pipe2(descriptors, O_NONBLOCK | O_CLOEXEC) != 0)
            throw std::runtime_error("input pipe failed");
        rlimit limit{};
        int selectedDescriptor = descriptors[0];
        if (getrlimit(RLIMIT_NOFILE, &limit) == 0 && limit.rlim_cur > 2048) {
            selectedDescriptor = fcntl(descriptors[0], F_DUPFD_CLOEXEC, 2048);
            close(descriptors[0]);
            if (selectedDescriptor < 0) {
                close(descriptors[1]);
                throw std::runtime_error("high input descriptor failed");
            }
        } else {
            std::cout << "high input descriptor case skipped: RLIMIT_NOFILE too low\n";
        }
        detector._fds.emplace_back(selectedDescriptor);
        detector._abs_min_x = std::numeric_limits<int>::min();
        detector._abs_max_x = std::numeric_limits<int>::max();
        detector._running.store(true);
        return descriptors[1];
    }

    static void startWorker(EdgeDetector& detector, std::shared_ptr<std::promise<void>> processed) {
        detector._thread = QThread::create([&detector, processed] {
            detector.processEvent(detector._fds.front().get());
            processed->set_value();
            detector.readLoop();
        });
        detector._thread->start();
    }

    static bool syncPending(const EdgeDetector& detector) { return detector._cursor_sync_pending.load(); }
    static bool cleanedUp(const EdgeDetector& detector) { return detector._thread == nullptr && detector._fds.empty(); }
    static double cursorX(const EdgeDetector& detector) { return detector._cursor_x; }
    static void confirm(EdgeDetector& detector, const QPoint& point) { detector.checkConfirmedCursor(point); }
    static void testGeometry(EdgeDetector& detector) {
        detector._virtual_geometry = QRect(0, 0, 1200, 1920);
        detector._screen_geometries = {detector._virtual_geometry};
        detector._screen_width = 1200;
        detector._screen_height = 1920;
        detector._running.store(true);
    }
};
}  // namespace logi::flow::ui

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    using namespace std::chrono_literals;
    using logi::flow::ui::EdgeDetector;
    using Access = logi::flow::ui::EdgeDetectorTestAccess;
    try {
        {
            EdgeDetector detector;
            Access::testGeometry(detector);
            detector.setCooldownMs(0);
            int edges = 0;
            QObject::connect(&detector, &EdgeDetector::edgeTriggered, [&] { ++edges; });
            detector.setCursorPosition(1199, 800, false);  // Unverified estimate cannot fire.
            Access::confirm(detector, {600, 900});
            if (edges)
                throw std::runtime_error("raw estimate authorized a switch");
            Access::confirm(detector, {1199, 900});
            Access::confirm(detector, {1199, 900});
            if (edges != 1)
                throw std::runtime_error("confirmed edge or rearm guard failed");
            detector.setCursorPosition(600, 900, false);  // Synthetic placement alone is not an edge.
            Access::confirm(detector, {600, 900});
            Access::confirm(detector, {5000, 900});  // Must not snap outside points onto edges.
            if (edges != 1)
                throw std::runtime_error("outside point became a synthetic edge");
            Access::confirm(detector, {1199, 900});
            if (edges != 2)
                throw std::runtime_error("trusted center did not rearm");
        }
        EdgeDetector detector;
        const int writer = Access::attachPipe(detector);
        input_event motion{};
        motion.type = EV_REL;
        motion.code = REL_X;
        motion.value = 1;
        if (write(writer, &motion, sizeof(motion)) != sizeof(motion))
            throw std::runtime_error("synthetic motion write failed");
        input_event absolute{};
        absolute.type = EV_ABS;
        absolute.code = ABS_X;
        absolute.value = std::numeric_limits<int>::max();
        if (write(writer, &absolute, sizeof(absolute)) != sizeof(absolute))
            throw std::runtime_error("synthetic absolute motion write failed");
        auto processed = std::make_shared<std::promise<void>>();
        auto done = processed->get_future();
        Access::startWorker(detector, processed);
        // Deliberately do not service the GUI event loop while the worker asks
        // for QCursor::pos(). A blocking queued request deadlocks stop().
        if (done.wait_for(1s) != std::future_status::ready || !Access::syncPending(detector))
            throw std::runtime_error("worker blocked waiting for GUI cursor sampling");
        for (int i = 0; i < 500; ++i) {
            static_cast<void>(write(writer, &motion, sizeof(motion)));
            detector.setCursorPosition(100, 100, false);
            detector.updateScreenGeometry();
            detector.setEdgeThreshold(i % 10);
            detector.setCooldownMs(i % 500);
        }
        const auto start = std::chrono::steady_clock::now();
        detector.stop();
        if (std::chrono::steady_clock::now() - start > 1s || !Access::cleanedUp(detector))
            throw std::runtime_error("stop did not join worker and release input descriptors");
        detector.setCursorPosition(100, 100);
        const double stoppedPosition = Access::cursorX(detector);
        detector.setCursorPosition(std::numeric_limits<double>::quiet_NaN(), 0);
        if (Access::cursorX(detector) != stoppedPosition)
            throw std::runtime_error("non-finite cursor input changed state");
        QCoreApplication::processEvents();
        if (Access::cursorX(detector) != stoppedPosition)
            throw std::runtime_error("stale queued cursor sample changed stopped detector");
        detector.stop();
        const int restartedWriter = Access::attachPipe(detector);
        detector.setCursorPosition(100, 100);
        const double restartedPosition = Access::cursorX(detector);
        QCoreApplication::processEvents();
        if (Access::cursorX(detector) != restartedPosition)
            throw std::runtime_error("old cursor sample crossed a restart generation");
        detector.stop();
        close(restartedWriter);
        close(writer);
    } catch (const std::exception& error) {
        std::cerr << "edge detector regression: " << error.what() << '\n';
        return 1;
    }
}
