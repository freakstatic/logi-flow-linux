#include "logi/flow/ui/EdgeDetector.hpp"

#include <QCursor>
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
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <mutex>
#include <optional>
#include <poll.h>
#include <vector>

namespace logi::flow::ui {

namespace {

bool hasScreenAtPoint(const QVector<QRect>& screens, const QPoint& point) {
    return std::ranges::any_of(screens, [&](const QRect& screen) { return screen.contains(point); });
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
        const QPointF clamped(
            std::clamp(cursor->x(), static_cast<double>(screen.left()), static_cast<double>(screen.right())),
            std::clamp(cursor->y(), static_cast<double>(screen.top()), static_cast<double>(screen.bottom())));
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
    return (y - static_cast<double>(screen.top())) / span;
}

double normalizedScreenHorizontalPosition(const QRect& screen, double x) {
    const double span = std::max(1, screen.width() - 1);
    return (x - static_cast<double>(screen.left())) / span;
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

    const std::scoped_lock lock(_geometry_mutex, _cursor_mutex);
    _virtual_geometry = total;
    _screen_geometries.clear();
    for (const QRect& screen : screens)
        _screen_geometries.append(screen.translated(-total.left(), -total.top()));
    _screen_width = total.width();
    _screen_height = total.height();

    if (!_cursor_initialized) {
        // Start cursor in center of screen
        _cursor_x = _screen_width / 2.0;
        _cursor_y = _screen_height / 2.0;
        _cursor_initialized = true;
    }
}

void EdgeDetector::setEdgeThreshold(int pixels) {
    QMutexLocker lock(&_geometry_mutex);
    _edge_threshold = std::max(0, pixels);
}

void EdgeDetector::setCooldownMs(int ms) {
    QMutexLocker lock(&_geometry_mutex);
    _cooldown_ms = std::max(0, ms);
}

bool EdgeDetector::isRunning() const {
    return _running.load();
}

bool EdgeDetector::supportsSystemCursorPosition() {
    return QGuiApplication::platformName() == QStringLiteral("xcb") &&
           qEnvironmentVariable("XDG_SESSION_TYPE").compare("x11", Qt::CaseInsensitive) == 0;
}

void EdgeDetector::setCursorPosition(double x, double y, bool disarmIfAtEdge) {
    if (!std::isfinite(x) || !std::isfinite(y))
        return;
    const std::scoped_lock lock(_geometry_mutex, _cursor_mutex);
    const double maxX = _screen_width > 0 ? static_cast<double>(_screen_width - 1) : 0.0;
    const double maxY = _screen_height > 0 ? static_cast<double>(_screen_height - 1) : 0.0;
    _cursor_x = std::clamp(x, 0.0, maxX);
    _cursor_y = std::clamp(y, 0.0, maxY);
    _cursor_initialized = true;

    QPointF cursor(_cursor_x, _cursor_y);
    const QRect currentScreen = locateScreenForCursor(_screen_geometries, &cursor);
    if (currentScreen.isValid()) {
        _cursor_x = cursor.x();
        _cursor_y = cursor.y();
    }

    // Peer Flow handoff intentionally places the cursor on an edge. Do not let
    // that synthetic placement immediately trigger a local outbound switch;
    // re-arm only after the cursor moves away from the exposed desktop edge.
    bool onExposedEdge = false;
    if (currentScreen.isValid()) {
        const QPoint point(qRound(_cursor_x), qRound(_cursor_y));
        if (_cursor_x <= currentScreen.left() + _edge_threshold) {
            onExposedEdge = !hasScreenAtPoint(_screen_geometries, QPoint(currentScreen.left() - 1, point.y()));
        } else if (_cursor_x >= currentScreen.right() - _edge_threshold) {
            onExposedEdge = !hasScreenAtPoint(_screen_geometries, QPoint(currentScreen.right() + 1, point.y()));
        } else if (_cursor_y <= currentScreen.top() + _edge_threshold) {
            onExposedEdge = !hasScreenAtPoint(_screen_geometries, QPoint(point.x(), currentScreen.top() - 1));
        } else if (_cursor_y >= currentScreen.bottom() - _edge_threshold) {
            onExposedEdge = !hasScreenAtPoint(_screen_geometries, QPoint(point.x(), currentScreen.bottom() + 1));
        }
    }
    if (disarmIfAtEdge) {
        _disarm_until_leave_edge = onExposedEdge;
    } else if (_disarm_until_leave_edge && !onExposedEdge) {
        _disarm_until_leave_edge = false;
    }
}

bool EdgeDetector::syncCursorPositionFromSystem(bool disarmIfAtEdge) {
    if (QThread::currentThread() != thread()) {
        // Never block the input worker on the GUI: stop() joins that worker
        // on the GUI thread. Coalesce requests and invalidate them on stop.
        if (_cursor_sync_pending.exchange(true))
            return true;
        const auto generation = _generation.load();
        const bool invoked = QMetaObject::invokeMethod(
            this,
            [this, generation, disarmIfAtEdge]() {
                if (generation != _generation.load())
                    return;
                _cursor_sync_pending.store(false);
                if (_running.load())
                    syncCursorPositionFromSystem(disarmIfAtEdge);
            },
            Qt::QueuedConnection);
        if (!invoked)
            _cursor_sync_pending.store(false);
        return invoked;
    }
    if (!supportsSystemCursorPosition())
        return false;  // Qt Wayland caches per-client positions; never trust it globally.
    const QPoint globalPos = QCursor::pos();

    QRect virtualGeometry;
    {
        QMutexLocker lock(&_geometry_mutex);
        virtualGeometry = _virtual_geometry;
    }
    if (!virtualGeometry.isValid() || virtualGeometry.isEmpty())
        return false;

    if (disarmIfAtEdge)
        setCursorPosition(static_cast<double>(globalPos.x()) - virtualGeometry.left(),
                          static_cast<double>(globalPos.y()) - virtualGeometry.top(), true);
    else
        checkConfirmedCursor(globalPos);
    return true;
}

namespace {

// Returns the eventN device name (e.g. "Logitech MX Master 3") by reading
// EVIOCGNAME.  Returns an empty string on failure.
std::string queryEventDeviceName(int fd) {
    std::array<char, 256> namebuf{};
    if (ioctl(fd, EVIOCGNAME(namebuf.size()), namebuf.data()) < 0)
        return {};
    return std::string(namebuf.begin(), std::ranges::find(namebuf, '\0'));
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

// Checks whether an opened /dev/input/eventN descriptor is a mouse candidate
// (has EV_REL+EV_KEY, REL_X/REL_Y, BTN_MOUSE, and is not a filtered keyboard/hub).
bool isMouseCandidateDevice(int fd, const QString& path, std::string& deviceName) {
    unsigned long evbits = 0;
    if (ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), &evbits) < 0)
        return false;
    if (!(evbits & (1UL << EV_REL)) || !(evbits & (1UL << EV_KEY)))
        return false;

    unsigned long relbits = 0;
    if (ioctl(fd, EVIOCGBIT(EV_REL, sizeof(relbits)), &relbits) < 0)
        return false;
    if (!((relbits & (1UL << REL_X)) && (relbits & (1UL << REL_Y))))
        return false;

    // Reject devices that don't have BTN_MOUSE under EV_KEY — many Logitech
    // keyboards advertise REL_X/REL_Y but aren't pointing devices.
    constexpr size_t kKeyBitsetBytes = (KEY_CNT + 7) / 8;
    constexpr size_t kKeyBitsetWords = (kKeyBitsetBytes + sizeof(unsigned long) - 1) / sizeof(unsigned long);
    std::array<unsigned long, kKeyBitsetWords> keybits{};
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits.data()) >= 0) {
        constexpr size_t kBitsPerWord = sizeof(unsigned long) * 8;
        const size_t word = BTN_MOUSE / kBitsPerWord;
        const size_t bit = BTN_MOUSE % kBitsPerWord;
        if ((keybits[word] & (1UL << bit)) == 0) {
            qDebug() << "EdgeDetector: skipping" << path
                     << "(no BTN_MOUSE):" << QString::fromStdString(queryEventDeviceName(fd));
            return false;
        }
    }

    // Some HID devices (e.g. Logitech MX Keys keyboard) advertise BTN_MOUSE on
    // top of REL_X/REL_Y; also skip USB receiver hub nodes.
    deviceName = queryEventDeviceName(fd);
    const auto devNameLower = QString::fromStdString(deviceName).toLower();
    static const QSet<QString> kSkipNameNeedles = {
        QStringLiteral("keyboard"),       QStringLiteral("keys"),     QStringLiteral("consumer control"),
        QStringLiteral("system control"), QStringLiteral("receiver"),
    };
    for (const QString& needle : kSkipNameNeedles) {
        if (devNameLower.contains(needle)) {
            qDebug() << "EdgeDetector: skipping" << path << "(filtered name):" << deviceName.c_str();
            return false;
        }
    }
    return true;
}

std::vector<pollfd> buildDevicePollList(const std::vector<core::UniqueFd>& fds, const core::UniqueFd& wakeFd) {
    std::vector<pollfd> pending;
    pending.reserve(fds.size() + (wakeFd ? 1u : 0u));
    for (const auto& fd : fds)
        pending.push_back({.fd = fd.get(), .events = POLLIN, .revents = 0});
    if (wakeFd)
        pending.push_back({.fd = wakeFd.get(), .events = POLLIN, .revents = 0});
    return pending;
}

}  // namespace

QStringList EdgeDetector::findMouseDevices() const {
    QStringList devices;
    _candidates.clear();

    QDir dir("/dev/input");
    QStringList entries = dir.entryList(QStringList("event*"), QDir::Files | QDir::System, QDir::Name);
    // Sort numerically so event4 beats event11 in iteration order; otherwise
    // a multi-device keyboard (e.g. event11) can be picked over the actual
    // mouse (e.g. event4) just because "11" < "4" lexically.
    // Qt5 QStringList iterators return int from operator- rather than difference_type,
    // so use std::sort instead of std::ranges::sort here.
    std::sort(entries.begin(), entries.end(), [](const QString& a, const QString& b) {
        const int na = eventNumberFromPath("/dev/input/" + a);
        const int nb = eventNumberFromPath("/dev/input/" + b);
        return na < nb;
    });

    for (const QString& name : entries) {
        const QString path = "/dev/input/" + name;
        core::UniqueFd fdGuard(open(path.toLatin1().constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
        if (!fdGuard)
            continue;

        std::string devName;
        if (!isMouseCandidateDevice(fdGuard.get(), path, devName))
            continue;

        // Close before sysfs lookup; fdGuard ensures no leak or double-close.
        fdGuard.reset();
        const QString qName = QString::fromStdString(devName);
        const QString qUniq = eventDeviceUniq(path);
        const QString hidrawPath = eventDeviceToHidraw(path);
        qDebug() << "EdgeDetector: candidate mouse" << path << qName << "uniq=" << qUniq << "hidraw=" << hidrawPath;
        _candidates.append(MouseCandidate{path, qName, qUniq, hidrawPath});
        devices.append(path);
    }

    return devices;
}

void EdgeDetector::setPreferredDevice(const QString& path) {
    QMutexLocker lock(&_geometry_mutex);
    _preferred_device_path = path;
}

QVector<EdgeDetector::MouseCandidate> EdgeDetector::deviceCandidates() const {
    return _candidates;
}

void EdgeDetector::refreshDeviceCandidates() {
    findMouseDevices();
}

int EdgeDetector::openDevices(const QStringList& devices) {
    if (devices.isEmpty()) {
        return -1;
    }

    // If the user pinned a specific device, only open that one.  The probe
    // would just confirm what the user already told us.
    QStringList toOpen = devices;
    QString preferredPath;
    {
        QMutexLocker lock(&_geometry_mutex);
        preferredPath = _preferred_device_path;
    }
    if (!preferredPath.isEmpty()) {
        const int idx = toOpen.indexOf(preferredPath);
        if (idx >= 0) {
            toOpen = QStringList{preferredPath};
        } else {
            // Stale preference (device unplugged) — fall through to auto.
            qDebug() << "EdgeDetector: preferred device" << preferredPath << "not found, falling back to probe";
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
        core::UniqueFd fd(open(path.toLatin1().constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
        if (!fd)
            continue;
        _fds.push_back(std::move(fd));
    }
    if (_fds.empty())
        return -1;

    // Default selection: the first device.  The probe in readLoop() may
    // promote a different one if it sees motion on another fd.  When the
    // user has pinned a device, _fds has exactly one element, so the
    // probe is a no-op.
    const int primaryFd = _fds.front().get();
    _selected_device_name = QString::fromStdString(queryEventDeviceName(primaryFd));
    input_absinfo absInfo{};
    if (ioctl(primaryFd, EVIOCGABS(ABS_X), &absInfo) >= 0) {
        _abs_min_x = absInfo.minimum;
        _abs_max_x = absInfo.maximum;
    }
    if (ioctl(primaryFd, EVIOCGABS(ABS_Y), &absInfo) >= 0) {
        _abs_min_y = absInfo.minimum;
        _abs_max_y = absInfo.maximum;
    }
    return 0;
}

void EdgeDetector::closeDevices() {
    _fds.clear();
}

void EdgeDetector::emitStatus(const QString& message) {
    qDebug() << "EdgeDetector:" << message;
    emit statusMessage(message);
}

bool EdgeDetector::start() {
    if (_running.load()) {
        return true;
    }
    stop();  // Also reap a worker that exited on an input error.

    if (!supportsSystemCursorPosition()) {
        // Do not open a motion worker whose cursor source cannot confirm
        // desktop positions. Candidate refresh is an independent UI operation.
        emit errorOccurred(tr("Evdev global edges require native X11; select the InputCapture portal on Wayland"));
        return false;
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

    _wake_fd.reset(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC));
    _running.store(true);

    syncCursorPositionFromSystem(true);

    qDebug() << "EdgeDetector: started monitoring" << _fds.size() << "input device(s)";

    // Start read loop in a background thread.  We intentionally do NOT
    // connect QThread::finished to a closeDevices() slot: when stop()+start()
    // are called in quick succession (e.g. user changes the device picker),
    // the old thread's queued finished() signal would fire after the new
    // thread has already opened its fds, closing them out from under the
    // new readLoop().  stop() calls closeDevices() explicitly instead.
    _thread = QThread::create([this]() { readLoop(); });
    _thread->start();
    return true;
}

void EdgeDetector::stop() {
    _running.store(false);
    if (_wake_fd) {
        const std::uint64_t one = 1;
        static_cast<void>(::write(_wake_fd.get(), &one, sizeof(one)));
    }
    if (_thread) {
        // poll() wakes immediately on _wake_fd (or bounded timeout when
        // tests launch readLoop directly without start()). Never close
        // descriptors while their worker is alive.
        _thread->wait();
        delete _thread;
        _thread = nullptr;
    }
    _wake_fd.reset();
    ++_generation;
    {
        QMutexLocker lock(&_cursor_mutex);
        _last_trigger.reset();
    }
    _cursor_sync_pending.store(false);
    closeDevices();
}

void EdgeDetector::probeActiveDevice() {
    if (_fds.size() <= 1)
        return;

    auto pending = buildDevicePollList(_fds, _wake_fd);
    QHash<int, int> eventCounts;
    using ProbeClock = std::chrono::steady_clock;
    const auto probeStart = ProbeClock::now();
    constexpr auto kProbeDuration = std::chrono::milliseconds(1500);
    constexpr auto kComparisonWindow = std::chrono::milliseconds(200);
    std::optional<ProbeClock::time_point> firstPointerMotion;
    // Observe briefly after the first pointer-axis event so simultaneous
    // devices can be compared. Scroll-only events must not select a mouse.
    while (ProbeClock::now() - probeStart < kProbeDuration && _running.load()) {
        const int r = poll(pending.data(), pending.size(), 100);
        if (r < 0 && errno != EINTR)
            break;
        if (r <= 0)
            continue;
        for (const auto& device : pending) {
            const int fd = device.fd;
            if (fd == _wake_fd.get() || (device.revents & POLLIN) == 0)
                continue;
            input_event ev{};
            int drained = 0;
            while (_running.load() && read(fd, &ev, sizeof(ev)) == sizeof(ev)) {
                if (ev.type == EV_REL && (ev.code == REL_X || ev.code == REL_Y)) {
                    eventCounts[fd] = eventCounts.value(fd, 0) + 1;
                    if (!firstPointerMotion.has_value())
                        firstPointerMotion = ProbeClock::now();
                }
                if (++drained > 64)
                    break;  // don't get stuck behind a flood
            }
        }
        if (firstPointerMotion.has_value() && ProbeClock::now() - *firstPointerMotion >= kComparisonWindow)
            break;
    }

    int winnerFd = _fds.front().get();
    if (!eventCounts.isEmpty()) {
        int bestFd = -1;
        int bestCount = 0;
        for (auto it = eventCounts.cbegin(); it != eventCounts.cend(); ++it) {
            if (it.value() > bestCount || (it.value() == bestCount && it.key() < bestFd)) {
                bestFd = it.key();
                bestCount = it.value();
            }
        }
        if (bestFd >= 0)
            winnerFd = bestFd;
        if (winnerFd != _fds.front().get()) {
            emitStatus(tr("probe selected fd=%1 over fd=%2 (events: %3 vs %4)")
                           .arg(winnerFd)
                           .arg(_fds.front().get())
                           .arg(bestCount)
                           .arg(eventCounts.value(_fds.front().get(), 0)));
            input_absinfo absInfo{};
            if (ioctl(winnerFd, EVIOCGABS(ABS_X), &absInfo) >= 0) {
                _abs_min_x = absInfo.minimum;
                _abs_max_x = absInfo.maximum;
            }
            if (ioctl(winnerFd, EVIOCGABS(ABS_Y), &absInfo) >= 0) {
                _abs_min_y = absInfo.minimum;
                _abs_max_y = absInfo.maximum;
            }
            _selected_device_name = QString::fromStdString(queryEventDeviceName(winnerFd));
        }
    } else {
        emitStatus(tr("probe: no motion on any of %1 devices, keeping first").arg(_fds.size()));
    }

    // Close every other fd via UniqueFd erasure so the main loop only consumes
    // motion from the active device.
    std::erase_if(_fds, [winnerFd](const core::UniqueFd& fd) { return fd.get() != winnerFd; });
}

void EdgeDetector::readLoop() {
    {
        QMutexLocker gl(&_geometry_mutex);
        qDebug() << "EdgeDetector: readLoop started, screen=" << _screen_width << "x" << _screen_height
                 << "devices=" << _fds.size() << "threshold=" << _edge_threshold;
    }

    probeActiveDevice();
    auto pending = buildDevicePollList(_fds, _wake_fd);

    if (!_fds.empty()) {
        const QString prettyName =
            _selected_device_name.isEmpty() ? QStringLiteral("unknown device") : _selected_device_name;
        QString mode;
        {
            QMutexLocker lock(&_geometry_mutex);
            mode = _preferred_device_path.isEmpty() ? QStringLiteral("auto") : QStringLiteral("pinned");
        }
        emitStatus(tr("monitoring fd=%1 (%2) [mode=%3]").arg(_fds.front().get()).arg(prettyName).arg(mode));
    }

    int eventCount = 0;

    bool deviceError = false;
    while (_running.load()) {
        const int ret = poll(pending.data(), pending.size(), 100);
        if (ret < 0) {
            if (errno == EINTR)
                continue;
            deviceError = true;
            break;
        }
        if (ret == 0)
            continue;  // timeout, check _running

        bool inputFailed = false;
        for (const auto& device : pending) {
            if (device.fd == _wake_fd.get()) {
                if ((device.revents & POLLIN) != 0) {
                    std::uint64_t ignored = 0;
                    static_cast<void>(::read(_wake_fd.get(), &ignored, sizeof(ignored)));
                }
                continue;
            }
            if ((device.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                inputFailed = true;
                break;
            }
            if ((device.revents & POLLIN) != 0) {
                processEvent(device.fd);
                eventCount++;
            }
        }
        if (inputFailed) {
            deviceError = true;
            break;
        }
        if (!_running.load())
            break;

        if (eventCount > 0 && eventCount % 500 == 0) {
            qDebug() << "EdgeDetector: input batches=" << eventCount << "(awaiting GUI cursor confirmation)";
        }
    }
    const bool stoppedUnexpectedly = deviceError && _running.load();
    _running.store(false);
    if (stoppedUnexpectedly)
        emit errorOccurred(tr("Input device disconnected or failed; edge detection stopped"));
}

void EdgeDetector::checkConfirmedCursor(const QPoint& globalPosition) {
    std::unique_lock geometryLock(_geometry_mutex, std::defer_lock);
    std::unique_lock cursorLock(_cursor_mutex, std::defer_lock);
    std::lock(geometryLock, cursorLock);
    if (!_running.load() || !_virtual_geometry.isValid())
        return;
    // Evaluate the supplied confirmation, never the estimate concurrently
    // modified by the input worker. Reject gaps/out-of-layout points, don't snap
    // them onto a synthetic edge.
    const QPoint point = globalPosition - _virtual_geometry.topLeft();
    QRect screen;
    for (const QRect& candidate : _screen_geometries)
        if (candidate.contains(point)) {
            screen = candidate;
            break;
        }
    if (!screen.isValid())
        return;
    _cursor_x = point.x();
    _cursor_y = point.y();
    std::optional<int> side;
    double position = 0;
    if (point.x() <= screen.left() + _edge_threshold &&
        !hasScreenAtPoint(_screen_geometries, {screen.left() - 1, point.y()})) {
        side = Left;
        position = normalizedScreenPosition(screen, point.y());
    } else if (point.x() >= screen.right() - _edge_threshold &&
               !hasScreenAtPoint(_screen_geometries, {screen.right() + 1, point.y()})) {
        side = Right;
        position = normalizedScreenPosition(screen, point.y());
    } else if (point.y() <= screen.top() + _edge_threshold &&
               !hasScreenAtPoint(_screen_geometries, {point.x(), screen.top() - 1})) {
        side = Top;
        position = normalizedScreenHorizontalPosition(screen, point.x());
    } else if (point.y() >= screen.bottom() - _edge_threshold &&
               !hasScreenAtPoint(_screen_geometries, {point.x(), screen.bottom() + 1})) {
        side = Bottom;
        position = normalizedScreenHorizontalPosition(screen, point.x());
    }
    if (_disarm_until_leave_edge) {
        if (!side)
            _disarm_until_leave_edge = false;
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (side && (!_last_trigger || now - *_last_trigger >= std::chrono::milliseconds(_cooldown_ms))) {
        _last_trigger = now;
        _disarm_until_leave_edge = true;
        cursorLock.unlock();
        geometryLock.unlock();
        emit edgeTriggered(*side, *side == Left || *side == Top ? Reverse : Forward, std::clamp(position, 0.0, 1.0));
    }
}

void EdgeDetector::processEvent(int fd) {
    input_event ev{};
    bool sawPointerMotion = false;
    // A continuously active device must not starve edge checks or shutdown.
    // Raw evdev deltas never authorize an edge (checkConfirmedCursor reads
    // QCursor::pos() on the GUI thread), so only detect pointer motion here.
    for (int drained = 0; drained < 256 && _running.load(); ++drained) {
        const ssize_t n = read(fd, &ev, sizeof(ev));
        if (n != sizeof(ev))
            break;
        if ((ev.type == EV_REL && (ev.code == REL_X || ev.code == REL_Y)) ||
            (ev.type == EV_ABS && (ev.code == ABS_X || ev.code == ABS_Y))) {
            sawPointerMotion = true;
        }
    }

    if (sawPointerMotion)
        syncCursorPositionFromSystem();
}

}  // namespace logi::flow::ui
