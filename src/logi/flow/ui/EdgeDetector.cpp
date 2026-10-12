#include "logi/flow/ui/EdgeDetector.hpp"

#include <QCursor>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPointF>
#include <QScreen>
#include <QSet>
#include <QString>
#include <QTextStream>
#include <QTimer>

#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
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

namespace {

// Returns the eventN device name (e.g. "Logitech MX Master 3") by reading
// EVIOCGNAME.  Returns an empty string on failure.
std::string queryEventDeviceName(int fd) {
    std::array<char, 256> namebuf{};
    if (ioctl(fd, EVIOCGNAME(namebuf.size()), namebuf.data()) < 0)
        return {};
    const size_t len = ::strnlen(namebuf.data(), namebuf.size());
    return std::string(namebuf.data(), len);
}

// Extracts the trailing integer from a path like "/dev/input/event12" so we
// can sort event devices numerically instead of lexicographically
// (event0, event1, event10, event11, event2, event3, ...).
int eventNumberFromPath(const QString& path) {
    const QString base = path.section('/', -1);  // "event12"
    const QString num = base.section('e', -1);   // "12" (right of last 'e')
    bool ok = false;
    const int n = num.toInt(&ok);
    return ok ? n : -1;
}

// Reads a small sysfs file and returns the trimmed contents.
// Returns an empty string on failure.
QString readSysfsFile(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    return QTextStream(&f).readAll().trimmed();
}

// Given a /dev/input/eventN path, returns the HID uniq string from sysfs.
// The uniq is a stable identifier (e.g. "4c-47-74-93") that can be used
// to correlate with /dev/hidrawN devices.  Returns empty on failure.
QString eventDeviceUniq(const QString& eventPath) {
    const QString base = eventPath.section('/', -1);  // "event9"
    return readSysfsFile(QStringLiteral("/sys/class/input/%1/device/uniq").arg(base));
}

// Given a /dev/input/eventN path, finds the corresponding /dev/hidrawN
// device via sysfs.  The input device's grandparent directory (the HID
// device) contains a "hidraw/" subdirectory with the hidrawN name.
// Returns the /dev/hidrawN path or empty if not found.
QString eventDeviceToHidraw(const QString& eventPath) {
    const QString base = eventPath.section('/', -1);  // "event9"
    // /sys/class/input/eventN/device is a symlink to ../../inputM.
    // QFileInfo::canonicalFilePath() resolves it to the real path, e.g.:
    //   /sys/devices/.../0003:046D:4082.000B/input/input29
    // The HID device is two levels up from input29:
    //   input29 -> input -> 0003:046D:4082.000B (has hidraw/ subdir)
    const QString sysfsDevicePath = QStringLiteral("/sys/class/input/%1/device").arg(base);
    const QFileInfo deviceInfo(sysfsDevicePath);
    if (!deviceInfo.exists())
        return {};
    const QString canonical = deviceInfo.canonicalFilePath();
    if (canonical.isEmpty())
        return {};
    // Go up two levels: input29 -> input -> HID device
    const QDir inputDir(canonical);
    const QDir hidDeviceDir(inputDir.absoluteFilePath("../.."));
    const QString hidrawDirPath = hidDeviceDir.absoluteFilePath("hidraw");
    const QDir hidrawDir(hidrawDirPath);
    if (!hidrawDir.exists())
        return {};
    const QStringList entries = hidrawDir.entryList(QStringList("hidraw*"), QDir::Dirs | QDir::NoDotAndDotDot);
    if (entries.isEmpty())
        return {};
    // Use the first hidraw entry (there's typically only one).
    return QStringLiteral("/dev/%1").arg(entries.first());
}

}  // namespace

QStringList EdgeDetector::findMouseDevices() const {
    QStringList devices;
    m_candidates.clear();

    QDir dir("/dev/input");
    QStringList entries = dir.entryList(QStringList("event*"), QDir::Files | QDir::System, QDir::Name);
    // Sort numerically so event4 beats event11 in iteration order; otherwise
    // a multi-device keyboard (e.g. event11) can be picked over the actual
    // mouse (e.g. event4) just because "11" < "4" lexically.
    std::sort(entries.begin(), entries.end(), [](const QString& a, const QString& b) {
        const int na = eventNumberFromPath("/dev/input/" + a);
        const int nb = eventNumberFromPath("/dev/input/" + b);
        return na < nb;
    });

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

        if (!((relbits & (1UL << REL_X)) && (relbits & (1UL << REL_Y)))) {
            close(fd);
            continue;
        }

        // Reject devices that don't have BTN_MOUSE under EV_KEY — many
        // Logitech keyboards (e.g. MX Keys reports axes over HID) advertise
        // REL_X/REL_Y but aren't pointing devices.  Accepting them caused the
        // EdgeDetector to latch onto a keyboard instead of the real mouse.
        if (evbits & (1UL << EV_KEY)) {
            // KEY_CNT is defined in <linux/input.h>.  Round up to cover all
            // key codes via the bitset passed to EVIOCGBIT.
            constexpr size_t kKeyBitsetBytes = (KEY_CNT + 7) / 8;
            constexpr size_t kKeyBitsetWords = (kKeyBitsetBytes + sizeof(unsigned long) - 1) / sizeof(unsigned long);
            unsigned long keybits[kKeyBitsetWords] = {};
            if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) >= 0) {
                constexpr size_t kBitsPerWord = sizeof(unsigned long) * 8;
                const size_t word = BTN_MOUSE / kBitsPerWord;
                const size_t bit = BTN_MOUSE % kBitsPerWord;
                const bool hasMouseButton = (keybits[word] & (1UL << bit)) != 0;
                if (!hasMouseButton) {
                    qDebug() << "EdgeDetector: skipping" << path
                             << "(no BTN_MOUSE):" << QString::fromStdString(queryEventDeviceName(fd));
                    close(fd);
                    continue;
                }
            }
        }

        // Some HID devices (e.g. Logitech MX Keys keyboard) do advertise
        // BTN_MOUSE on top of REL_X/REL_Y but are still keyboards, not real
        // pointing devices.  Filter those out by name to avoid the
        // EdgeDetector grabbing the keyboard's event node and missing all
        // real mouse motion.  Also filter out Logitech USB Receiver nodes —
        // the receiver is a hub, not a mouse.  The actual mouse (e.g. MX
        // Master 3) has its own /dev/input/eventX node.
        const std::string devName = queryEventDeviceName(fd);
        const auto devNameLower = QString::fromStdString(devName).toLower();
        static const QSet<QString> kSkipNameNeedles = {
            QStringLiteral("keyboard"),       QStringLiteral("keys"),     QStringLiteral("consumer control"),
            QStringLiteral("system control"), QStringLiteral("receiver"),
        };
        bool isKeyboard = false;
        for (const QString& needle : kSkipNameNeedles) {
            if (devNameLower.contains(needle)) {
                qDebug() << "EdgeDetector: skipping" << path << "(filtered name):" << devName.c_str();
                isKeyboard = true;
                break;
            }
        }
        close(fd);
        if (isKeyboard)
            continue;

        // This is a mouse-like device.  Cache it for the UI's device picker
        // and include it in the auto-detect candidate set.  Also resolve
        // the HID uniq and the corresponding /dev/hidrawN path via sysfs
        // so the UI can correlate this input device with the daemon's
        // flow device.
        const QString qName = QString::fromStdString(devName);
        const QString qUniq = eventDeviceUniq(path);
        const QString hidrawPath = eventDeviceToHidraw(path);
        qDebug() << "EdgeDetector: candidate mouse" << path << qName << "uniq=" << qUniq << "hidraw=" << hidrawPath;
        m_candidates.append(MouseCandidate{path, qName, qUniq, hidrawPath});
        devices.append(path);
    }

    return devices;
}

void EdgeDetector::setPreferredDevice(const QString& path) {
    m_preferredDevicePath = path;
}

QVector<EdgeDetector::MouseCandidate> EdgeDetector::deviceCandidates() const {
    return m_candidates;
}

int EdgeDetector::openDevices(const QStringList& devices) {
    if (devices.isEmpty()) {
        return -1;
    }

    // If the user pinned a specific device, only open that one.  The probe
    // would just confirm what the user already told us.
    QStringList toOpen = devices;
    if (!m_preferredDevicePath.isEmpty()) {
        const int idx = toOpen.indexOf(m_preferredDevicePath);
        if (idx >= 0) {
            toOpen = QStringList{m_preferredDevicePath};
        } else {
            // Stale preference (device unplugged) — fall through to auto.
            qDebug() << "EdgeDetector: preferred device" << m_preferredDevicePath << "not found, falling back to probe";
        }
    }

    // Open every candidate mouse.  Earlier logic only opened the first one,
    // but a host can have multiple real mice (e.g. unifying receiver mouse
    // on event4 plus a direct-USB MX Master 3 on event9) and only the one
    // the user is actually moving will produce events.  `start()` runs a
    // short probe and closes the silent ones — that avoids latching onto
    // a wrong device (e.g. an idle receiver mouse) when the active mouse
    // is on a different HID node.
    for (const QString& path : toOpen) {
        int fd = open(path.toLatin1().constData(), O_RDONLY | O_NONBLOCK);
        if (fd < 0)
            continue;
        m_fds.append(fd);
    }
    if (m_fds.isEmpty())
        return -1;

    // Default selection: the first device.  The probe in start() may
    // promote a different one if it sees motion on another fd.  When the
    // user has pinned a device, m_fds has exactly one element, so the
    // probe is a no-op.
    m_selectedDeviceName = QString::fromStdString(queryEventDeviceName(m_fds.first()));
    input_absinfo absInfo{};
    if (ioctl(m_fds.first(), EVIOCGABS(ABS_X), &absInfo) >= 0) {
        m_absMinX = absInfo.minimum;
        m_absMaxX = absInfo.maximum;
    }
    if (ioctl(m_fds.first(), EVIOCGABS(ABS_Y), &absInfo) >= 0) {
        m_absMinY = absInfo.minimum;
        m_absMaxY = absInfo.maximum;
    }
    return 0;
}

void EdgeDetector::closeDevices() {
    for (int fd : m_fds) {
        ::close(fd);
    }
    m_fds.clear();
}

void EdgeDetector::emitStatus(const QString& message) {
    qDebug() << "EdgeDetector:" << message;
    emit statusMessage(message);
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

    const int openedDeviceCount = m_fds.size();
    qDebug() << "EdgeDetector: started monitoring" << openedDeviceCount << "input device(s)";

    // Start read loop in a background thread.  We intentionally do NOT
    // connect QThread::finished to a closeDevices() slot: when stop()+start()
    // are called in quick succession (e.g. user changes the device picker),
    // the old thread's queued finished() signal would fire after the new
    // thread has already opened its fds, closing them out from under the
    // new readLoop().  stop() calls closeDevices() explicitly instead.
    m_thread = QThread::create([this]() { readLoop(); });
    m_thread->start();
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

    // --- Device probe ----------------------------------------------------
    // If more than one mouse is open, watch them for a short window and
    // close the silent ones.  This handles hosts with multiple pointing
    // devices (e.g. unifying receiver mouse on event4 plus a direct-USB
    // MX Master 3 on event9) where the user is only moving one of them.
    if (m_fds.size() > 1) {
        QHash<int, int> eventCounts;
        using ProbeClock = std::chrono::steady_clock;
        const auto probeStart = ProbeClock::now();
        const auto probeDuration = std::chrono::milliseconds(1500);
        const auto comparisonWindow = std::chrono::milliseconds(200);
        std::optional<ProbeClock::time_point> firstPointerMotion;
        // Observe briefly after the first pointer-axis event so simultaneous
        // devices can be compared. Scroll-only events must not select a mouse.
        while (ProbeClock::now() - probeStart < probeDuration && m_running.load()) {
            FD_ZERO(&readfds);
            for (int fd : m_fds)
                FD_SET(fd, &readfds);
            struct timeval ptv;
            ptv.tv_sec = 0;
            ptv.tv_usec = 100000;
            int r = select(maxFd, &readfds, nullptr, nullptr, &ptv);
            if (r <= 0)
                continue;
            for (int fd : m_fds) {
                if (!FD_ISSET(fd, &readfds))
                    continue;
                struct input_event ev;
                int drained = 0;
                while (read(fd, &ev, sizeof(ev)) == sizeof(ev)) {
                    if (ev.type == EV_REL && (ev.code == REL_X || ev.code == REL_Y)) {
                        eventCounts[fd] = eventCounts.value(fd, 0) + 1;
                        if (!firstPointerMotion.has_value())
                            firstPointerMotion = ProbeClock::now();
                    }
                    if (++drained > 64)
                        break;  // don't get stuck behind a flood
                }
            }
            if (firstPointerMotion.has_value() && ProbeClock::now() - *firstPointerMotion >= comparisonWindow)
                break;
        }
        // Promote the fd with the most motion.  If multiple devices saw
        // motion (rare — usually a unifying receiver emitting on more
        // than one node), keep the lower-numbered event device since that
        // tends to be the "real" mouse interface.
        if (!eventCounts.isEmpty()) {
            int bestFd = -1;
            int bestCount = 0;
            for (auto it = eventCounts.cbegin(); it != eventCounts.cend(); ++it) {
                if (it.value() > bestCount || (it.value() == bestCount && it.key() < bestFd)) {
                    bestFd = it.key();
                    bestCount = it.value();
                }
            }
            if (bestFd >= 0 && bestFd != m_fds.first()) {
                emitStatus(tr("probe selected fd=%1 over fd=%2 (events: %3 vs %4)")
                               .arg(bestFd)
                               .arg(m_fds.first())
                               .arg(bestCount)
                               .arg(eventCounts.value(m_fds.first(), 0)));
                // Re-query ABS range and name for the winning device.
                input_absinfo absInfo{};
                if (ioctl(bestFd, EVIOCGABS(ABS_X), &absInfo) >= 0) {
                    m_absMinX = absInfo.minimum;
                    m_absMaxX = absInfo.maximum;
                }
                if (ioctl(bestFd, EVIOCGABS(ABS_Y), &absInfo) >= 0) {
                    m_absMinY = absInfo.minimum;
                    m_absMaxY = absInfo.maximum;
                }
                m_selectedDeviceName = QString::fromStdString(queryEventDeviceName(bestFd));
            }
            // Close every other fd so the main loop only consumes motion
            // from the active device (no double-cursor drift).
            QList<int> keep{bestFd >= 0 ? bestFd : m_fds.first()};
            for (int fd : m_fds) {
                if (!keep.contains(fd))
                    ::close(fd);
            }
            m_fds = keep;
            // Rebuild maxFd now that we've closed most fds.
            maxFd = 0;
            for (int fd : m_fds)
                maxFd = std::max(maxFd, fd);
            maxFd += 1;
        } else {
            emitStatus(tr("probe: no motion on any of %1 devices, keeping first").arg(m_fds.size()));
            if (m_fds.size() > 1) {
                const int keepFd = m_fds.first();
                for (int fd : m_fds) {
                    if (fd != keepFd)
                        ::close(fd);
                }
                m_fds = QList<int>{keepFd};
                maxFd = keepFd + 1;
            }
        }
    }
    // --- End probe -------------------------------------------------------

    if (!m_fds.isEmpty()) {
        const QString prettyName =
            m_selectedDeviceName.isEmpty() ? QStringLiteral("unknown device") : m_selectedDeviceName;
        const QString mode = m_preferredDevicePath.isEmpty() ? QStringLiteral("auto") : QStringLiteral("pinned");
        emitStatus(tr("monitoring fd=%1 (%2) [mode=%3]").arg(m_fds.first()).arg(prettyName).arg(mode));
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
