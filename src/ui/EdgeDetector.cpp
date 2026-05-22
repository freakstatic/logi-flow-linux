#include "ui/EdgeDetector.h"

#include <QGuiApplication>
#include <QScreen>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QTimer>

#include <QDateTime>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/input.h>
#include <cerrno>
#include <cstring>
#include <algorithm>

namespace logi {

// EV_ABS axes we track for cursor position
static constexpr int kAbsX = ABS_X;
static constexpr int kAbsY = ABS_Y;

EdgeDetector::EdgeDetector(QObject *parent)
    : QObject(parent)
{
    updateScreenGeometry();

    // Re-read screen geometry when screens change
    // QGuiApplication doesn't inherit QObject in Qt5, so we use
    // QGuiApplication::screens() periodically instead.
}

EdgeDetector::~EdgeDetector()
{
    stop();
}

void EdgeDetector::updateScreenGeometry()
{
    // Use combined geometry of all screens
    QRect total;
    for (auto *screen : QGuiApplication::screens()) {
        total = total.united(screen->geometry());
    }
    QMutexLocker lock(&m_geometryMutex);
    m_screenWidth = total.width();
    m_screenHeight = total.height();

    if (!m_cursorInitialized) {
        // Start cursor in center of screen
        m_cursorX = m_screenWidth / 2.0;
        m_cursorY = m_screenHeight / 2.0;
        m_cursorInitialized = true;
    }
}

void EdgeDetector::setEdgeThreshold(int pixels)
{
    m_edgeThreshold = pixels;
}

void EdgeDetector::setCooldownMs(int ms)
{
    m_cooldownMs = ms;
}

bool EdgeDetector::isRunning() const
{
    return m_running.load();
}

void EdgeDetector::setCursorPosition(double x, double y, bool disarmIfAtEdge)
{
    QMutexLocker geomLock(&m_geometryMutex);
    QMutexLocker cursorLock(&m_cursorMutex);
    m_cursorX = std::clamp(x, 0.0, double(m_screenWidth));
    m_cursorY = std::clamp(y, 0.0, double(m_screenHeight));
    m_cursorInitialized = true;
    // Peer Flow handoff intentionally places the cursor on an edge. Do not let
    // that synthetic placement immediately trigger a local outbound switch;
    // re-arm only after the cursor moves away from both edges.
    m_disarmUntilLeaveEdge = disarmIfAtEdge && (m_cursorX <= m_edgeThreshold || m_cursorX >= m_screenWidth - m_edgeThreshold);
}

QStringList EdgeDetector::findMouseDevices() const
{
    QStringList devices;
    QDir dir("/dev/input");
    const auto entries = dir.entryList(QStringList("event*"), QDir::Files | QDir::System, QDir::Name);

    for (const QString &name : entries) {
        QString path = "/dev/input/" + name;
        int fd = open(path.toLatin1().constData(), O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;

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
            // This is a mouse device
            char namebuf[256] = {};
            if (ioctl(fd, EVIOCGNAME(sizeof(namebuf)), namebuf) >= 0) {
                // Skip Logitech USB Receiver (keyboard part) — we want mouse only
                // But actually we want ANY device that reports REL_X/REL_Y
            }
            devices.append(path);
        }
        close(fd);
    }

    return devices;
}

int EdgeDetector::openDevices(const QStringList &devices)
{
    if (devices.isEmpty()) return -1;

    // Use the first mouse device found
    for (const QString &path : devices) {
        int fd = open(path.toLatin1().constData(), O_RDONLY | O_NONBLOCK);
        if (fd >= 0) {
            // Try to grab the device (exclusive access) — fail gracefully
            // We DON'T grab because we only want to observe, not consume events
            m_fds.append(fd);
        }
    }
    return m_fds.isEmpty() ? -1 : 0;
}

void EdgeDetector::closeDevices()
{
    for (int fd : m_fds) {
        ::close(fd);
    }
    m_fds.clear();
}

bool EdgeDetector::start()
{
    if (m_running.load()) return true;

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

    // Start read loop in a background thread
    m_thread = QThread::create([this]() { readLoop(); });
    connect(m_thread, &QThread::finished, this, &EdgeDetector::onReadLoopFinished);
    m_thread->start();

    qDebug() << "EdgeDetector: started monitoring" << m_fds.size() << "input device(s)";
    return true;
}

void EdgeDetector::stop()
{
    if (!m_running.load()) return;
    m_running.store(false);
    if (m_thread) {
        m_thread->wait(2000);
        if (m_thread->isRunning()) {
            m_thread->terminate();
            m_thread->wait(1000);
        }
        m_thread->deleteLater();
        m_thread = nullptr;
    }
    closeDevices();
}

void EdgeDetector::onReadLoopFinished()
{
    closeDevices();
}

void EdgeDetector::readLoop()
{
    // Build fd_set for select()
    fd_set readfds;
    int maxFd = 0;
    for (int fd : m_fds) {
        if (fd > maxFd) maxFd = fd;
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
        tv.tv_usec = 100000; // 100ms

        int ret = select(maxFd, &readfds, nullptr, nullptr, &tv);
        if (ret < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (ret == 0) continue; // timeout, check m_running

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

        double x = m_cursorX;
        double y = m_cursorY;

        if (eventCount > 0 && eventCount % 500 == 0) {
            qDebug() << "EdgeDetector: cursor=" << x << "," << y << "screen=" << m_screenWidth << "x" << m_screenHeight << "events=" << eventCount;
        }

        int direction = -1;
        double pos = 0.0;

        if (x <= m_edgeThreshold) {
            direction = Reverse; // left edge
            pos = y / double(m_screenHeight);
        } else if (x >= m_screenWidth - m_edgeThreshold) {
            direction = Forward; // right edge
            pos = y / double(m_screenHeight);
        }

        if (m_disarmUntilLeaveEdge) {
            if (direction < 0) {
                m_disarmUntilLeaveEdge = false;
                qDebug() << "EdgeDetector: re-armed after leaving peer-warp edge";
            } else {
                continue;
            }
        }

        if (direction >= 0) {
            // Cooldown check
            qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (now - lastTriggerMs >= m_cooldownMs) {
                lastTriggerMs = now;
                pos = std::clamp(pos, 0.0, 1.0);
                qDebug() << "EdgeDetector: FIRING edgeTriggered direction=" << direction << "pos=" << pos << "cursor=" << x << "," << y;
                emit edgeTriggered(direction, pos);
            }
        }
    }
}

void EdgeDetector::processEvent(int fd)
{
    struct input_event ev;
    while (true) {
        ssize_t n = read(fd, &ev, sizeof(ev));
        if (n != sizeof(ev)) break;

        if (ev.type == EV_REL) {
            int screenWidth = 0;
            int screenHeight = 0;
            {
                QMutexLocker geomLock(&m_geometryMutex);
                screenWidth = m_screenWidth;
                screenHeight = m_screenHeight;
            }
            QMutexLocker lock(&m_cursorMutex);
            switch (ev.code) {
            case REL_X:
                m_cursorX += ev.value;
                // Clamp to screen bounds
                m_cursorX = std::clamp(m_cursorX, 0.0, double(screenWidth));
                break;
            case REL_Y:
                m_cursorY += ev.value;
                m_cursorY = std::clamp(m_cursorY, 0.0, double(screenHeight));
                break;
            case REL_WHEEL:
            case REL_HWHEEL:
                // Ignore scroll events
                break;
            default:
                break;
            }
        } else if (ev.type == EV_ABS) {
            QMutexLocker lock(&m_cursorMutex);
            switch (ev.code) {
            case ABS_X:
                // Touchpad absolute X — map to screen coords
                // These are typically 0-1024 or similar
                m_cursorX = ev.value; // Will need scaling if touchpad
                break;
            case ABS_Y:
                m_cursorY = ev.value;
                break;
            }
        } else if (ev.type == EV_SYN) {
            // End of event frame — position updated for this frame
        }
    }
}

} // namespace logi