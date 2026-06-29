#include "logi/flow/ui/EdgeDetector.hpp"

#include <QCursor>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPointF>
#include <QScreen>
#include <QTimer>

#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <optional>

namespace logi::flow::ui {

namespace {

bool hasScreenAtPoint(const QVector<QRect>& screens, const QPoint& point) {
    for (const QRect& screen : screens) {
        if (screen.contains(point))
            return true;
    }
    return false;
}

QRect locateScreenForCursor(const QVector<QRect>& screens, QPointF* cursor) {
    if (!cursor)
        return QRect();

    const QPoint rounded(qRound(cursor->x()), qRound(cursor->y()));
    for (const QRect& screen : screens) {
        if (screen.contains(rounded))
            return screen;
    }

    QRect nearest;
    QPointF snapped = *cursor;
    double bestDistance = 0.0;
    for (const QRect& screen : screens) {
        const QPointF clamped(std::clamp(cursor->x(), double(screen.left()), double(screen.right())),
                              std::clamp(cursor->y(), double(screen.top()), double(screen.bottom())));
        const double dx = cursor->x() - clamped.x();
        const double dy = cursor->y() - clamped.y();
        const double distance = (dx * dx) + (dy * dy);
        if (!nearest.isValid() || distance < bestDistance) {
            nearest = screen;
            snapped = clamped;
            bestDistance = distance;
        }
    }

    if (nearest.isValid())
        *cursor = snapped;
    return nearest;
}

double normalizedScreenPosition(const QRect& screen, double y) {
    const double span = std::max(1, screen.height() - 1);
    return (y - double(screen.top())) / span;
}

double normalizedScreenHorizontalPosition(const QRect& screen, double x) {
    const double span = std::max(1, screen.width() - 1);
    return (x - double(screen.left())) / span;
}

}  // namespace

EdgeDetector::EdgeDetector(QObject* parent) : QObject(parent) {
    updateScreenGeometry();

    // Re-read screen geometry when screens change
    // QGuiApplication doesn't inherit QObject in Qt5, so we use
    // QGuiApplication::screens() periodically instead.
}

EdgeDetector::~EdgeDetector() {
    stop();
}

void EdgeDetector::updateScreenGeometry() {
    QVector<QRect> screens;
    QRect total;
    for (auto* screen : QGuiApplication::screens()) {
        const QRect geometry = screen->geometry();
        if (!geometry.isValid() || geometry.isEmpty())
            continue;
        screens.append(geometry);
        total = total.isValid() ? total.united(geometry) : geometry;
    }

    QMutexLocker lock(&m_geometryMutex);
    m_virtualGeometry = total;
    m_screenGeometries.clear();
    for (const QRect& screen : screens)
        m_screenGeometries.append(screen.translated(-total.left(), -total.top()));
    m_screenWidth = total.width();
    m_screenHeight = total.height();

    if (!m_cursorInitialized) {
        // Start cursor in center of screen
        m_cursorX = m_screenWidth / 2.0;
        m_cursorY = m_screenHeight / 2.0;
        m_cursorInitialized = true;
    }
}

void EdgeDetector::setEdgeThreshold(int pixels) {
    m_edgeThreshold = pixels;
}

void EdgeDetector::setCooldownMs(int ms) {
    m_cooldownMs = ms;
}

bool EdgeDetector::isRunning() const {
    return m_running.load();
}

void EdgeDetector::setCursorPosition(double x, double y, bool disarmIfAtEdge) {
    QMutexLocker geomLock(&m_geometryMutex);
    QMutexLocker cursorLock(&m_cursorMutex);
    const double maxX = m_screenWidth > 0 ? double(m_screenWidth - 1) : 0.0;
    const double maxY = m_screenHeight > 0 ? double(m_screenHeight - 1) : 0.0;
    m_cursorX = std::clamp(x, 0.0, maxX);
    m_cursorY = std::clamp(y, 0.0, maxY);
    m_cursorInitialized = true;

    QPointF cursor(m_cursorX, m_cursorY);
    const QRect currentScreen = locateScreenForCursor(m_screenGeometries, &cursor);
    if (currentScreen.isValid()) {
        m_cursorX = cursor.x();
        m_cursorY = cursor.y();
    }

    // Peer Flow handoff intentionally places the cursor on an edge. Do not let
    // that synthetic placement immediately trigger a local outbound switch;
    // re-arm only after the cursor moves away from the exposed desktop edge.
    bool onExposedEdge = false;
    if (currentScreen.isValid()) {
        const QPoint point(qRound(m_cursorX), qRound(m_cursorY));
        if (m_cursorX <= currentScreen.left() + m_edgeThreshold) {
            onExposedEdge = !hasScreenAtPoint(m_screenGeometries, QPoint(currentScreen.left() - 1, point.y()));
        } else if (m_cursorX >= currentScreen.right() - m_edgeThreshold) {
            onExposedEdge = !hasScreenAtPoint(m_screenGeometries, QPoint(currentScreen.right() + 1, point.y()));
        } else if (m_cursorY <= currentScreen.top() + m_edgeThreshold) {
            onExposedEdge = !hasScreenAtPoint(m_screenGeometries, QPoint(point.x(), currentScreen.top() - 1));
        } else if (m_cursorY >= currentScreen.bottom() - m_edgeThreshold) {
            onExposedEdge = !hasScreenAtPoint(m_screenGeometries, QPoint(point.x(), currentScreen.bottom() + 1));
        }
    }
    if (disarmIfAtEdge) {
        m_disarmUntilLeaveEdge = onExposedEdge;
    } else if (m_disarmUntilLeaveEdge && !onExposedEdge) {
        m_disarmUntilLeaveEdge = false;
    }
}

bool EdgeDetector::syncCursorPositionFromSystem(bool disarmIfAtEdge) {
    QPoint globalPos;
    if (QThread::currentThread() == thread()) {
        globalPos = QCursor::pos();
    } else {
        const bool invoked = QMetaObject::invokeMethod(
            this, [&globalPos]() { globalPos = QCursor::pos(); }, Qt::BlockingQueuedConnection);
        if (!invoked)
            return false;
    }

    QRect virtualGeometry;
    {
        QMutexLocker lock(&m_geometryMutex);
        virtualGeometry = m_virtualGeometry;
    }
    if (!virtualGeometry.isValid() || virtualGeometry.isEmpty())
        return false;

    setCursorPosition(double(globalPos.x() - virtualGeometry.left()), double(globalPos.y() - virtualGeometry.top()),
                      disarmIfAtEdge);
    return true;
}

QStringList EdgeDetector::findMouseDevices() const {
    QStringList devices;
    QDir dir("/dev/input");
    const auto entries = dir.entryList(QStringList("event*"), QDir::Files | QDir::System, QDir::Name);

    for (const QString& name : entries) {
        QString path = "/dev/input/" + name;
        int fd = open(path.toLatin1().constData(), O_RDONLY | O_NONBLOCK);
        if (fd < 0) {
            continue;
        }

        // Check if this device emits relative X/Y events (mouse-like)
        unsigned long evbits = 0;
        if (ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), &evbits) < 0) {
            close(fd);
            continue;
        }

        // Must support EV_REL
        if (!(evbits & (1UL << EV_REL))) {
            close(fd);
            continue;
        }

        // Check for REL_X and REL_Y
        unsigned long relbits = 0;
        if (ioctl(fd, EVIOCGBIT(EV_REL, sizeof(relbits)), &relbits) < 0) {
            close(fd);
            continue;
        }

        if ((relbits & (1UL << REL_X)) && (relbits & (1UL << REL_Y))) {
            // This is a mouse-like device.  We accept all devices that report
            // REL_X/REL_Y (mice, trackballs, Logitech receiver mouse part).
            devices.append(path);
        }
        close(fd);
    }

    return devices;
}

int EdgeDetector::openDevices(const QStringList& devices) {
    if (devices.isEmpty()) {
        return -1;
    }

    // Use only the first mouse device found.  Opening all mouse devices
    // causes duplicate motion events (touchpad + external mouse both
    // fire REL_X/REL_Y), resulting in double cursor displacement.
    const QString& path = devices.first();
    int fd = open(path.toLatin1().constData(), O_RDONLY | O_NONBLOCK);
    if (fd >= 0) {
        // We DON'T grab because we only want to observe, not consume events.
        m_fds.append(fd);

        // Query the absolute axis range for touchpad scaling.
        // If the device reports ABS_X/ABS_Y, we need to scale from
        // the device's range to screen pixels.
        input_absinfo absInfo{};
        if (ioctl(fd, EVIOCGABS(ABS_X), &absInfo) >= 0) {
            m_absMinX = absInfo.minimum;
            m_absMaxX = absInfo.maximum;
        }
        if (ioctl(fd, EVIOCGABS(ABS_Y), &absInfo) >= 0) {
            m_absMinY = absInfo.minimum;
            m_absMaxY = absInfo.maximum;
        }
    }
    return m_fds.isEmpty() ? -1 : 0;
}

void EdgeDetector::closeDevices() {
    for (int fd : m_fds) {
        ::close(fd);
    }
    m_fds.clear();
}

bool EdgeDetector::start() {
    if (m_running.load()) {
        return true;
    }

    auto devices = findMouseDevices();
    if (devices.isEmpty()) {
        emit errorOccurred("No mouse input devices found in /dev/input/");
        return false;
    }

    if (openDevices(devices) < 0) {
        emit errorOccurred("Could not open any mouse input device");
        return false;
    }

    m_running.store(true);

    syncCursorPositionFromSystem(true);

    // Start read loop in a background thread
    m_thread = QThread::create([this]() { readLoop(); });
    connect(m_thread, &QThread::finished, this, &EdgeDetector::onReadLoopFinished);
    m_thread->start();

    qDebug() << "EdgeDetector: started monitoring" << m_fds.size() << "input device(s)";
    return true;
}

void EdgeDetector::stop() {
    if (!m_running.load()) {
        return;
    }
    m_running.store(false);
    if (m_thread) {
        // The read loop polls m_running every 100ms via select(), so
        // wait(2000) should always succeed.  Do not use terminate()
        // as it can leave mutexes locked and resources leaked.
        m_thread->wait(2000);
        m_thread->deleteLater();
        m_thread = nullptr;
    }
    closeDevices();
}

void EdgeDetector::onReadLoopFinished() {
    closeDevices();
}

void EdgeDetector::readLoop() {
    // Build fd_set for select()
    fd_set readfds;
    int maxFd = 0;
    for (int fd : m_fds) {
        if (fd > maxFd) {
            maxFd = fd;
        }
    }
    maxFd += 1;

    qint64 lastTriggerMs = 0;

    {
        QMutexLocker gl(&m_geometryMutex);
        qDebug() << "EdgeDetector: readLoop started, screen=" << m_screenWidth << "x" << m_screenHeight
                 << "devices=" << m_fds.size() << "threshold=" << m_edgeThreshold;
    }

    int eventCount = 0;
    int edgeCheckCount = 0;

    while (m_running.load()) {
        FD_ZERO(&readfds);
        for (int fd : m_fds) {
            FD_SET(fd, &readfds);
        }

        // Use select with 100ms timeout for responsiveness
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 100000;  // 100ms

        int ret = select(maxFd, &readfds, nullptr, nullptr, &tv);
        if (ret < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (ret == 0) {
            continue;  // timeout, check m_running
        }

        for (int fd : m_fds) {
            if (FD_ISSET(fd, &readfds)) {
                processEvent(fd);
                eventCount++;
            }
        }

        // Check if cursor is at edge
        QMutexLocker cursorLock(&m_cursorMutex);
        QMutexLocker geomLock(&m_geometryMutex);

        if (m_screenWidth <= 0 || m_screenHeight <= 0) {
            if (edgeCheckCount++ % 100 == 0)
                qDebug() << "EdgeDetector: screen geometry is invalid" << m_screenWidth << "x" << m_screenHeight;
            continue;
        }

        QPointF cursor(m_cursorX, m_cursorY);
        const QRect currentScreen = locateScreenForCursor(m_screenGeometries, &cursor);
        if (currentScreen.isValid()) {
            m_cursorX = cursor.x();
            m_cursorY = cursor.y();
        }

        double x = m_cursorX;
        double y = m_cursorY;

        if (eventCount > 0 && eventCount % 500 == 0) {
            qDebug() << "EdgeDetector: cursor=" << x << "," << y << "virtual=" << m_screenWidth << "x" << m_screenHeight
                     << "screen=" << currentScreen << "events=" << eventCount;
        }

        std::optional<int> side;
        std::optional<int> direction;
        double pos = 0.0;

        if (currentScreen.isValid()) {
            const QPoint point(qRound(x), qRound(y));
            if (x <= currentScreen.left() + m_edgeThreshold &&
                !hasScreenAtPoint(m_screenGeometries, QPoint(currentScreen.left() - 1, point.y()))) {
                side = Left;
                direction = Reverse;  // exposed left edge
                pos = normalizedScreenPosition(currentScreen, y);
            } else if (x >= currentScreen.right() - m_edgeThreshold &&
                       !hasScreenAtPoint(m_screenGeometries, QPoint(currentScreen.right() + 1, point.y()))) {
                side = Right;
                direction = Forward;  // exposed right edge
                pos = normalizedScreenPosition(currentScreen, y);
            } else if (y <= currentScreen.top() + m_edgeThreshold &&
                       !hasScreenAtPoint(m_screenGeometries, QPoint(point.x(), currentScreen.top() - 1))) {
                side = Top;
                direction = Reverse;  // exposed top edge
                pos = normalizedScreenHorizontalPosition(currentScreen, x);
            } else if (y >= currentScreen.bottom() - m_edgeThreshold &&
                       !hasScreenAtPoint(m_screenGeometries, QPoint(point.x(), currentScreen.bottom() + 1))) {
                side = Bottom;
                direction = Forward;  // exposed bottom edge
                pos = normalizedScreenHorizontalPosition(currentScreen, x);
            }
        }

        if (m_disarmUntilLeaveEdge) {
            if (!direction.has_value()) {
                m_disarmUntilLeaveEdge = false;
                qDebug() << "EdgeDetector: re-armed after leaving peer-warp edge";
            } else {
                continue;
            }
        }

        if (side.has_value() && direction.has_value()) {
            // Cooldown check
            qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - lastTriggerMs >= m_cooldownMs) {
                lastTriggerMs = now;
                pos = std::clamp(pos, 0.0, 1.0);
                qDebug() << "EdgeDetector: FIRING edgeTriggered side=" << side.value()
                         << " direction=" << direction.value() << "pos=" << pos << "cursor=" << x << "," << y;
                m_disarmUntilLeaveEdge = true;
                emit edgeTriggered(side.value(), direction.value(), pos);
            }
        }
    }
}

void EdgeDetector::processEvent(int fd) {
    struct input_event ev;
    bool sawPointerMotion = false;
    while (true) {
        ssize_t n = read(fd, &ev, sizeof(ev));
        if (n != sizeof(ev)) {
            break;
        }

        if (ev.type == EV_REL) {
            int screenWidth = 0;
            int screenHeight = 0;
            {
                QMutexLocker geomLock(&m_geometryMutex);
                screenWidth = m_screenWidth;
                screenHeight = m_screenHeight;
            }
            QMutexLocker lock(&m_cursorMutex);
            const double maxX = screenWidth > 0 ? double(screenWidth - 1) : 0.0;
            const double maxY = screenHeight > 0 ? double(screenHeight - 1) : 0.0;
            switch (ev.code) {
                case REL_X:
                    m_cursorX += ev.value;
                    // Clamp to screen bounds
                    m_cursorX = std::clamp(m_cursorX, 0.0, maxX);
                    sawPointerMotion = true;
                    break;
                case REL_Y:
                    m_cursorY += ev.value;
                    m_cursorY = std::clamp(m_cursorY, 0.0, maxY);
                    sawPointerMotion = true;
                    break;
                case REL_WHEEL:
                case REL_HWHEEL:
                    // Ignore scroll events
                    break;
                default:
                    break;
            }
        } else if (ev.type == EV_ABS) {
            int screenWidth = 0;
            int screenHeight = 0;
            {
                QMutexLocker geomLock(&m_geometryMutex);
                screenWidth = m_screenWidth;
                screenHeight = m_screenHeight;
            }
            QMutexLocker lock(&m_cursorMutex);
            switch (ev.code) {
                case ABS_X:
                    // Scale touchpad absolute X from device range to screen
                    // pixels.  Without this, raw values (e.g. 0–1024) are
                    // assigned directly to pixel coordinates, leaving the
                    // cursor stuck in the top-left quadrant.
                    if (m_absMaxX > m_absMinX && screenWidth > 0) {
                        m_cursorX = static_cast<double>(ev.value - m_absMinX) /
                                    static_cast<double>(m_absMaxX - m_absMinX) * static_cast<double>(screenWidth - 1);
                    } else {
                        m_cursorX = static_cast<double>(ev.value);
                    }
                    sawPointerMotion = true;
                    break;
                case ABS_Y:
                    if (m_absMaxY > m_absMinY && screenHeight > 0) {
                        m_cursorY = static_cast<double>(ev.value - m_absMinY) /
                                    static_cast<double>(m_absMaxY - m_absMinY) * static_cast<double>(screenHeight - 1);
                    } else {
                        m_cursorY = static_cast<double>(ev.value);
                    }
                    sawPointerMotion = true;
                    break;
            }
        } else if (ev.type == EV_SYN) {
            // End of event frame — position updated for this frame
        }
    }

    if (sawPointerMotion)
        syncCursorPositionFromSystem();
}

}  // namespace logi::flow::ui
