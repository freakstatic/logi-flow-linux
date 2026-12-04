#include "logi/flow/ui/PortalEdgeDetector.hpp"

#include <QCoreApplication>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSocketNotifier>
#include <QTimer>

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace logi::flow::ui {
struct PortalEdgeDetectorTestAccess {
    static void shortenLimits(PortalEdgeDetector& detector) {
        detector._watchdog.setInterval(150);
        detector._lifetime.setInterval(350);
    }
    static bool detached(const PortalEdgeDetector& detector) {
        return !detector._process && !detector._candidate && !detector._watchdog.isActive() &&
               !detector._lifetime.isActive() && !detector._suspend_limit.isActive();
    }
    static quint64 generation(const PortalEdgeDetector& detector) { return detector._generation; }
};
}

namespace {
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}
void output(QJsonObject row) {
    std::cout << QJsonDocument(row).toJson(QJsonDocument::Compact).constData() << '\n' << std::flush;
}
void spin(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}
int fakeHelper(int side) {
    const auto mode = qEnvironmentVariable("FLOW_PORTAL_TEST_MODE");
    if (mode == "bad-json") {
        std::cout << "invalid\n" << std::flush;
        return 0;
    }
    if (mode == "unarmed") {
        output({{"event", "edge"}, {"side", side}, {"position", .5}});
        return 0;
    }
    output({{"event", "armed"}});
    auto edge = [side, mode] {
        output({{"event", "edge"},
                {"side", mode == "wrong-side" ? (side + 1) % 4 : side},
                {"position", mode == "bad-position" ? 1.1 : .5}});
    };
    if (mode == "hung") {
        spin(1500);
        return 0;
    }
    if (mode == "delayed") {
        spin(500);
        edge();
        return 0;
    }
    edge();
    if (mode == "duplicate")
        edge();
    if (mode == "trailing")
        std::cout << "trailing" << std::flush;
    if (mode == "candidate-hang") {
        QTimer heartbeat;
        QObject::connect(&heartbeat, &QTimer::timeout, [] { output({{"event", "heartbeat"}}); });
        heartbeat.start(30);
        spin(1500);
    }
    return mode == "failed-exit" ? 1 : 0;
}
int continuousHelper(int side) {
    QTimer heartbeat;
    QObject::connect(&heartbeat, &QTimer::timeout, [] { output({{"event", "heartbeat"}}); });
    heartbeat.start(30);
    QByteArray input;
    quint64 configuration = 0;
    QVector<int> sides{side};
    int nextSide = 0;
    auto cycleOutput = [&](QJsonObject row, int actualSide) {
        if (configuration) {
            row.insert("configuration", QString::number(configuration));
            row.insert("barrierId", qEnvironmentVariable("FLOW_PORTAL_TEST_MODE") == "wrong-barrier"
                                        ? 999.
                                        : double(configuration * 4 + actualSide + 1));
        }
        output(row);
    };
    QSocketNotifier notifier(STDIN_FILENO, QSocketNotifier::Read);
    QObject::connect(&notifier, &QSocketNotifier::activated, [&] {
        char bytes[128];
        const auto size = ::read(STDIN_FILENO, bytes, sizeof(bytes));
        if (size <= 0) {
            QCoreApplication::quit();
            return;
        }
        input.append(bytes, int(size));
        while (input.contains('\n')) {
            const int end = input.indexOf('\n');
            const auto command = input.left(end);
            input.remove(0, end + 1);
            if (command == "CANCEL") {
                QCoreApplication::quit();
                return;
            }
            if (command == "PAUSE") {
                const auto mode = qEnvironmentVariable("FLOW_PORTAL_TEST_MODE");
                if (mode == "pause-hung")
                    continue;
                output({{"event", "paused"}});
                continue;
            }
            if (command.startsWith("CONFIG ")) {
                if (qEnvironmentVariable("FLOW_PORTAL_TEST_MODE") == "configuration-hung")
                    continue;
                const auto parts = command.split(' ');
                const auto previous = configuration;
                configuration = parts.value(1).toULongLong();
                sides.clear();
                for (const auto& value : parts.value(2).split(','))
                    if (value != "-")
                        sides.append(value.toInt());
                nextSide = 0;
                output({{"event", "configured"}, {"configuration", QString::number(configuration)}});

                output({{"event", "edge"},
                        {"configuration", QString::number(previous)},
                        {"barrierId", 1},
                        {"side", side},
                        {"position", .5}});
                continue;
            }
            const auto actualSide = sides.value(nextSide % std::max<qsizetype>(1, sides.size()), side);
            cycleOutput({{"event", "armed"}}, actualSide);
            if (command == "RESUME_GUARD" && qEnvironmentVariable("FLOW_PORTAL_TEST_MODE") != "wrong-guard")
                cycleOutput({{"event", "guarded"}}, actualSide);
            else {
                cycleOutput({{"event", "edge"}, {"side", actualSide}, {"position", .5}}, actualSide);
                ++nextSide;
            }
        }
    });
    if (QCoreApplication::arguments().contains("prepare"))
        output({{"event", "ready"}});
    else {
        output({{"event", "armed"}});
        output({{"event", "edge"}, {"side", side}, {"position", .5}});
    }
    return QCoreApplication::exec();
}
}

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    if (argc == 3 && QString(argv[1]) == "--portal-edge-helper")
        return fakeHelper(QString(argv[2]).toInt());
    if (argc >= 3 && QString(argv[1]) == "--portal-edge-helper-continuous")
        return continuousHelper(QString(argv[2]).toInt());
    using namespace logi::flow::ui;
    try {
        const QRect portrait(0, 0, 1200, 1920);
        require(portalBarrier(portrait, 1)->x1 == 1200, "right barrier uses pixel boundary");
        require(portalBarrier(portrait, 3)->y1 == 1920, "bottom barrier uses pixel boundary");
        require(portalBarrier(QRect(-1920, 20, 1920, 1200), 1)->x1 == 0, "offset landscape boundary");
        require(portalBarrier(portrait, 0)->x1 == 0 && portalBarrier(portrait, 2)->y1 == 0, "left/top boundaries");
        require(!portalBarrier(QRect(0, 0, 1, 2), 1) && !portalBarrier(portrait, 4), "invalid geometry/side rejected");

        require(
            !portalBarrier(
                QRect(QPoint(std::numeric_limits<int>::max() - 10, 0), QPoint(std::numeric_limits<int>::max(), 9)), 1),
            "boundary overflow rejected");
        require(portalEdgePosition(portrait, 1, {1200, 1919}) == 1, "vertical position conversion");
        require(portalEdgePosition(portrait, 2, {599.5, 0}) == .5, "horizontal position conversion");
        require(portalEdgePosition(portrait, 1, {1300, 3000}) == 1, "compositor overshoot clamped");
        require(!portalEdgePosition(portrait, 1, {0, std::numeric_limits<double>::quiet_NaN()}), "nonfinite rejected");
        require(!validPortalZones({}), "empty zones rejected");
        require(!validPortalZones({portrait, portrait}), "duplicate overlapping zones rejected");
        require(!validPortalZones({QRect(0, 0, 100, 100), QRect(99, 0, 100, 100)}), "overlapping zones rejected");
        const QVector<QRect> fourMonitors{
            QRect(0, 541, 1200, 1920),
            QRect(1200, 0, 1440, 2560),
            QRect(2640, 541, 3440, 1440),
            QRect(6080, 0, 1440, 2560),
        };
        require(validPortalZones(fourMonitors), "adjacent 4-monitor layout accepted");
        const auto leftBarriers = portalBarriers(fourMonitors, 0);
        require(leftBarriers.size() == 1 && leftBarriers[0].zone == fourMonitors[0] &&
                    leftBarriers[0].barrier.x1 == 0 && leftBarriers[0].barrier.y1 == 541 &&
                    leftBarriers[0].barrier.y2 == 2460,
                "4-monitor left edge placed only on outermost monitor");
        const auto rightBarriers = portalBarriers(fourMonitors, 1);
        require(rightBarriers.size() == 1 && rightBarriers[0].zone == fourMonitors[3] &&
                    rightBarriers[0].barrier.x1 == 7520 && rightBarriers[0].barrier.y1 == 0 &&
                    rightBarriers[0].barrier.y2 == 2559,
                "4-monitor right edge placed only on outermost monitor");
        require(portalBarriers(fourMonitors, 2).size() == 4 && portalBarriers(fourMonitors, 3).size() == 4,
                "4-monitor top/bottom edges cover all monitors without neighbors");
        const QVector<QRect> grid{
            QRect(0, 0, 1920, 1080),
            QRect(1920, 0, 1920, 1080),
            QRect(0, 1080, 1920, 1080),
            QRect(1920, 1080, 1920, 1080),
        };
        require(validPortalZones(grid) && portalBarriers(grid, 0).size() == 2 && portalBarriers(grid, 1).size() == 2 &&
                    portalBarriers(grid, 2).size() == 2 && portalBarriers(grid, 3).size() == 2,
                "2x2 grid places two outer barriers on each side");
        if (!PortalEdgeDetector::compiledIn()) {
            PortalEdgeDetector detector;
            detector.start(1);
            require(!detector.isActive(), "disabled portal build remains disarmed");
            return 0;
        }
        for (const char* mode : {"success", "failed-exit", "duplicate", "wrong-side", "bad-position", "unarmed",
                                 "bad-json", "trailing", "hung", "candidate-hang"}) {
            qputenv("FLOW_PORTAL_TEST_MODE", mode);
            PortalEdgeDetector detector;
            PortalEdgeDetectorTestAccess::shortenLimits(detector);
            int edges = 0;
            QObject::connect(&detector, &PortalEdgeDetector::edgeTriggered,
                             [&](int side, int direction, double position) {
                                 require(side == 1 && direction == 1 && position == .5, "verified helper edge fields");
                                 ++edges;
                             });
            detector.start(1);
            spin(500);
            require(PortalEdgeDetectorTestAccess::detached(detector),
                    "helper completion/error/time limit left a candidate or running timers");
            require(edges == (QString(mode) == "success" ? 1 : 0), mode);
        }
        qputenv("FLOW_PORTAL_TEST_MODE", "delayed");
        PortalEdgeDetector detector;
        int edges = 0;
        QObject::connect(&detector, &PortalEdgeDetector::edgeTriggered, [&] { ++edges; });
        detector.start(1);
        spin(40);
        detector.cancel();
        require(PortalEdgeDetectorTestAccess::detached(detector),
                "canceled helper retained a candidate or running timers");
        qputenv("FLOW_PORTAL_TEST_MODE", "success");
        detector.start(1);
        require(!detector.isActive(), "cannot overlap a closing capture session");
        spin(900);
        require(edges == 0, "cancelled helper output must be ignored");
        detector.start(1);
        spin(300);
        require(edges == 1 && !detector.isActive(), "cancelled helper cannot cross a new generation");
        PortalEdgeDetector automatic;
        PortalEdgeDetectorTestAccess::shortenLimits(automatic);
        int automaticEdges = 0, guards = 0;
        QObject::connect(&automatic, &PortalEdgeDetector::edgeTriggered, [&] { ++automaticEdges; });
        QObject::connect(&automatic, &PortalEdgeDetector::guardReleased, [&] { ++guards; });
        automatic.start(1, true);
        spin(400);
        require(automatic.isActive() && automaticEdges == 1, "continuous idle session expired or repeated an edge");
        automatic.resume(true);
        spin(100);
        require(guards == 1 && automaticEdges == 1, "return guard authorized a host switch");
        automatic.resume();
        automatic.resume();
        spin(100);
        require(automaticEdges == 2 && automatic.isActive(), "continuous resume duplicated or lost an edge");
        automatic.cancel();
        spin(800);
        require(!automatic.isActive() && automaticEdges == 2, "cancelled continuous session emitted a late edge");
        qputenv("FLOW_PORTAL_TEST_MODE", "wrong-guard");
        PortalEdgeDetector wrongGuard;
        int wrongEdges = 0;
        QObject::connect(&wrongGuard, &PortalEdgeDetector::edgeTriggered, [&] { ++wrongEdges; });
        wrongGuard.start(1, true);
        spin(100);
        wrongGuard.resume(true);
        spin(100);
        require(!wrongGuard.isActive() && wrongEdges == 1, "helper edge bypassed a requested return guard");
        qputenv("FLOW_PORTAL_TEST_MODE", "success");
        PortalEdgeDetector prepared;
        int preparedEdges = 0, preparedGuards = 0;
        QObject::connect(&prepared, &PortalEdgeDetector::edgeTriggered, [&] { ++preparedEdges; });
        QObject::connect(&prepared, &PortalEdgeDetector::guardReleased, [&] { ++preparedGuards; });
        prepared.start(1, true, false, false, true);
        spin(100);
        require(prepared.isActive() && !prepared.hasArmed() && preparedEdges == 0,
                "prepared consent enabled capture without resume");
        prepared.resume(true);
        spin(100);
        require(preparedGuards == 1 && preparedEdges == 0, "prepared resume lost the return guard");
        prepared.resume();
        spin(100);
        require(preparedEdges == 1, "prepared session did not resume ordinary edges");
        prepared.cancel();
        spin(800);
        for (const auto* mode : {"success", "pause-hung"}) {
            qputenv("FLOW_PORTAL_TEST_MODE", mode);
            PortalEdgeDetector paused;
            int pauseEdges = 0;
            QObject::connect(&paused, &PortalEdgeDetector::edgeTriggered, [&] { ++pauseEdges; });
            paused.start(1, true, false, false, true);
            spin(50);
            paused.suspend();
            paused.suspend();
            paused.resume(true);
            spin(QString(mode) == "pause-hung" ? 1200 : 100);
            if (QString(mode) == "pause-hung") {
                require(!paused.isActive() && pauseEdges == 0, "unresponsive pause left a live capture session");
            } else {
                require(paused.isActive() && paused.isSuspended() && pauseEdges == 0,
                        "suspension emitted an edge or discarded consent");
                paused.resume(true);
                spin(50);
                require(!paused.isSuspended() && pauseEdges == 0, "guarded resume switched the host");
                paused.cancel();
                spin(800);
            }
        }
        qputenv("FLOW_PORTAL_TEST_MODE", "success");
        PortalEdgeDetector racing;
        int racedEdges = 0, racedGuards = 0;
        bool interrupted = false;
        QObject::connect(&racing, &PortalEdgeDetector::statusMessage, [&](const QString& message) {
            if (!interrupted && message.startsWith("Automatic portal edge armed")) {
                interrupted = true;
                racing.suspend();
            }
        });
        QObject::connect(&racing, &PortalEdgeDetector::edgeTriggered, [&] { ++racedEdges; });
        QObject::connect(&racing, &PortalEdgeDetector::guardReleased, [&] { ++racedGuards; });
        racing.start(1, true, false, false, true);
        spin(50);
        racing.resume();
        spin(100);
        require(interrupted && racing.isActive() && racing.isSuspended() && racedEdges == 0,
                "edge racing ownership suspension escaped to switching or closed consent");
        racing.resume(true);
        spin(50);
        require(racedGuards == 1 && racedEdges == 0, "race recovery skipped the return guard");
        racing.cancel();
        spin(800);
        PortalEdgeDetector multi;
        QVector<int> multiEdges;
        int multiGuards = 0;
        QObject::connect(&multi, &PortalEdgeDetector::edgeTriggered, [&](int side) { multiEdges.append(side); });
        QObject::connect(&multi, &PortalEdgeDetector::guardReleased, [&] { ++multiGuards; });
        multi.configureSides({0, 1}, 7);
        multi.start(1, true, false, false, true);
        spin(100);
        const auto helperGeneration = PortalEdgeDetectorTestAccess::generation(multi);
        require(multi.isActive() && !multi.hasArmed() && multiEdges.isEmpty(),
                "multi-barrier preparation enabled capture or dispatched stale output");
        multi.resume();
        spin(70);
        multi.resume();
        spin(70);
        require(multiEdges == QVector<int>({0, 1}), "distinct barrier IDs did not route two independent sides");
        multi.configureSides({2, 3}, 8);
        spin(70);
        multi.resume(true);
        spin(70);
        multi.resume();
        spin(70);
        require(multiEdges == QVector<int>({0, 1, 2}) && multiGuards == 1 &&
                    PortalEdgeDetectorTestAccess::generation(multi) == helperGeneration,
                "layout replacement bypassed return guard, replayed stale edge, or created another consent helper");
        multi.configureSides({0}, 9);
        multi.configureSides({1}, 10);
        spin(100);
        multi.resume();
        spin(70);
        require(multiEdges.back() == 1 && multiEdges.size() == 4 && multi.isActive(),
                "rapid configuration updates installed a stale layout or overlapped barrier requests");
        multi.cancel();
        spin(800);
        for (const auto* mode : {"configuration-hung", "wrong-barrier"}) {
            qputenv("FLOW_PORTAL_TEST_MODE", mode);
            PortalEdgeDetector invalid;
            int invalidEdges = 0;
            QObject::connect(&invalid, &PortalEdgeDetector::edgeTriggered, [&] { ++invalidEdges; });
            invalid.configureSides({0, 1}, 1);
            invalid.start(1, true, false, false, true);
            spin(80);
            invalid.resume();
            spin(QString(mode) == "configuration-hung" ? 1200 : 80);
            require(!invalid.isActive() && invalidEdges == 0,
                    "unacknowledged configuration or wrong barrier identity authorized switching");
        }
    } catch (const std::exception& error) {
        std::cerr << "portal edge regression: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
