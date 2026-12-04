#include "logi/flow/ui/EdgeSide.hpp"
#include "logi/flow/ui/PortalEdgeDetector.hpp"

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QDBusUnixFileDescriptor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLibrary>
#include <QLockFile>
#include <QSaveFile>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QUuid>
#include <QVariantMap>

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <set>

namespace logi::flow::ui {
struct CaptureZone {
    uint width = 0, height = 0;
    int x = 0, y = 0;
};
struct CapturePoint {
    double x = 0, y = 0;
};
using CaptureZones = QList<CaptureZone>;
using CaptureMaps = QList<QVariantMap>;

QDBusArgument& operator<<(QDBusArgument& a, const CaptureZone& z) {
    a.beginStructure();
    a << z.width << z.height << z.x << z.y;
    a.endStructure();
    return a;
}
const QDBusArgument& operator>>(const QDBusArgument& a, CaptureZone& z) {
    a.beginStructure();
    a >> z.width >> z.height >> z.x >> z.y;
    a.endStructure();
    return a;
}
QDBusArgument& operator<<(QDBusArgument& a, const PortalBarrier& b) {
    a.beginStructure();
    a << b.x1 << b.y1 << b.x2 << b.y2;
    a.endStructure();
    return a;
}
const QDBusArgument& operator>>(const QDBusArgument& a, PortalBarrier& b) {
    a.beginStructure();
    a >> b.x1 >> b.y1 >> b.x2 >> b.y2;
    a.endStructure();
    return a;
}
QDBusArgument& operator<<(QDBusArgument& a, const CapturePoint& p) {
    a.beginStructure();
    a << p.x << p.y;
    a.endStructure();
    return a;
}
const QDBusArgument& operator>>(const QDBusArgument& a, CapturePoint& p) {
    a.beginStructure();
    a >> p.x >> p.y;
    a.endStructure();
    return a;
}
}  // namespace logi::flow::ui

Q_DECLARE_METATYPE(logi::flow::ui::CaptureZone)
Q_DECLARE_METATYPE(logi::flow::ui::CaptureZones)
Q_DECLARE_METATYPE(logi::flow::ui::CapturePoint)
Q_DECLARE_METATYPE(logi::flow::ui::PortalBarrier)
Q_DECLARE_METATYPE(logi::flow::ui::CaptureMaps)

namespace logi::flow::ui {
namespace {
const QString service = QStringLiteral("org.freedesktop.portal.Desktop");
const QString object = QStringLiteral("/org/freedesktop/portal/desktop");
const QString capture = QStringLiteral("org.freedesktop.portal.InputCapture");
const QString requestInterface = QStringLiteral("org.freedesktop.portal.Request");
const QString sessionInterface = QStringLiteral("org.freedesktop.portal.Session");

void output(QJsonObject row) {
    const QByteArray line = QJsonDocument(row).toJson(QJsonDocument::Compact) + '\n';
    // A stalled parent must not block this helper's capture-release timers.
    if (line.size() > 4096 || ::write(STDOUT_FILENO, line.constData(), line.size()) != line.size())
        ::_exit(1);  // OS teardown disconnects the dedicated portal sender.
}

// Restore tokens are opaque, single-use permission credentials. Never send them
// through helper stdout, arguments, environment or diagnostics. A dedicated lock
// serializes consumption/rotation, and an atomic owner-only file scopes them to
// this application's XDG config profile, independently of Flow pairing state.
class PortalPermissionStore {
public:
    bool take(QString* token) {
        const auto config = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
        if (config.isEmpty())
            return false;
        const auto directory = config + QStringLiteral("/LogiOptionsLinux/portal-input-capture");
        if (QFileInfo(directory).isSymLink() || !QDir().mkpath(directory) ||
            !QFile::setPermissions(directory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner))
            return false;
        _path = directory + QStringLiteral("/restore.json");
        _lock = std::make_unique<QLockFile>(directory + QStringLiteral("/restore.lock"));
        _lock->setStaleLockTime(0);  // A user may legitimately spend >30 seconds in the consent dialog.
        if (!_lock->tryLock(0))
            return false;
        QFile file(_path);
        if (!file.exists())
            return true;
        if (QFileInfo(file).isSymLink() || !file.open(QIODevice::ReadOnly) || file.size() > 16384)
            return false;
        const auto document = QJsonDocument::fromJson(file.readAll());
        file.close();
        const auto row = document.object();
        const auto value = row.value("restore_token");
        if (row.value("version").toInt() == 1 && value.isString() && valid(value.toString()))
            *token = value.toString();
        // Remove BEFORE Start: a crash, denial or failed request must not replay
        // a consumed token. Invalid stored data instead permits normal consent.
        return QFile::remove(_path);
    }
    bool replace(const QString& token) {
        if (!_lock || !_lock->isLocked())
            return false;
        if (!token.isEmpty()) {
            QSaveFile file(_path);
            const auto bytes =
                QJsonDocument(QJsonObject{{"version", 1}, {"restore_token", token}}).toJson(QJsonDocument::Compact);
            if (!file.open(QIODevice::WriteOnly) || !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner) ||
                file.write(bytes) != bytes.size() || !file.commit())
                return false;
        }
        _lock.reset();
        return true;
    }
    static bool valid(const QString& token) { return !token.isEmpty() && token.toUtf8().size() <= 4096; }

private:
    QString _path;
    std::unique_ptr<QLockFile> _lock;
};

// Minimal stable receiver ABI, resolved from the optional runtime libei.so.1.
// No sender/injection symbols or direct Wayland/X11 APIs are used. Signatures
// and enum values: https://libinput.pages.freedesktop.org/libei/api/libei_8h_source.html
class EiReceiver {
public:
    static constexpr int kEventDisconnect = 2;
    static constexpr int kEventSeatAdded = 3;
    static constexpr int kEventSeatRemoved = 4;
    static constexpr int kEventDeviceAdded = 5;
    static constexpr int kEventDeviceRemoved = 6;
    static constexpr int kEventDeviceStartEmulating = 200;

    static constexpr int kCapPointer = 1;
    static constexpr int kCapButton = 16;
    static constexpr int kCapScroll = 32;

    ~EiReceiver() {
        if (_context)
            _unref(_context);
    }
    bool open(int fd) {
        if (!_library.load()) {
            ::close(fd);
            return false;
        }
#define EI_RESOLVE(member, symbol)                                         \
    member = reinterpret_cast<decltype(member)>(_library.resolve(symbol)); \
    if (!member) {                                                         \
        ::close(fd);                                                       \
        return false;                                                      \
    }
        EI_RESOLVE(_new, "ei_new_receiver")
        EI_RESOLVE(_unref, "ei_unref")
        EI_RESOLVE(_name, "ei_configure_name")
        EI_RESOLVE(_setup, "ei_setup_backend_fd")
        EI_RESOLVE(_dispatch, "ei_dispatch")
        EI_RESOLVE(_event, "ei_get_event")
        EI_RESOLVE(_type, "ei_event_get_type")
        EI_RESOLVE(_seat, "ei_event_get_seat")
        EI_RESOLVE(_device, "ei_event_get_device")
        EI_RESOLVE(_release_event, "ei_event_unref")
        EI_RESOLVE(_seat_has, "ei_seat_has_capability")
        EI_RESOLVE(_device_has, "ei_device_has_capability")
        EI_RESOLVE(_bind, "ei_seat_bind_capabilities")
#undef EI_RESOLVE
        _get_fd = reinterpret_cast<decltype(_get_fd)>(_library.resolve("ei_get_fd"));
        _context = _new(nullptr);
        if (!_context) {
            ::close(fd);
            return false;
        }
        _name(_context, "Logi Flow pointer edge");
        return _setup(_context, fd) == 0;  // libei now owns fd, even on failure.
    }
    [[nodiscard]] int fd() const { return (_context && _get_fd) ? _get_fd(_context) : -1; }
    bool pump(bool* captureStarted) {
        _dispatch(_context);
        for (int count = 0; count < 256; ++count) {
            void* event = _event(_context);
            if (!event)
                break;
            const int kind = _type(event);
            bool valid = true;
            if (kind == kEventDisconnect || kind == kEventSeatRemoved) {
                valid = false;
            } else if (kind == kEventSeatAdded) {
                void* seat = _seat(event);
                // Mutter requires all three pointer capabilities together.
                valid = _seat_has(seat, kCapPointer) && _seat_has(seat, kCapScroll) && _seat_has(seat, kCapButton);
                if (valid)
                    _bind(seat, kCapPointer, kCapScroll, kCapButton, static_cast<void*>(nullptr));
            } else if (kind == kEventDeviceAdded) {
                void* device = _device(event);
                if (_device_has(device, kCapPointer))
                    _pointers.insert(device);
            } else if (kind == kEventDeviceRemoved) {
                _pointers.erase(_device(event));
            } else if (kind == kEventDeviceStartEmulating) {
                *captureStarted = true;
            }
            _release_event(event);  // Also acknowledges EI_EVENT_SYNC.
            if (!valid)
                return false;
        }
        return true;
    }
    bool ready() const { return !_pointers.empty(); }

private:
    QLibrary _library{QStringLiteral("libei.so.1")};
    void* _context = nullptr;
    std::set<void*> _pointers;
    void* (*_new)(void*) = nullptr;
    void* (*_unref)(void*) = nullptr;
    void (*_name)(void*, const char*) = nullptr;
    int (*_setup)(void*, int) = nullptr;
    int (*_get_fd)(void*) = nullptr;
    void (*_dispatch)(void*) = nullptr;
    void* (*_event)(void*) = nullptr;
    int (*_type)(void*) = nullptr;
    void* (*_seat)(void*) = nullptr;
    void* (*_device)(void*) = nullptr;
    void* (*_release_event)(void*) = nullptr;
    bool (*_seat_has)(void*, int) = nullptr;
    bool (*_device_has)(void*, int) = nullptr;
    void (*_bind)(void*, ...) = nullptr;
};

}  // namespace

class InputCaptureHelper final : public QObject {
    Q_OBJECT
public:
    explicit InputCaptureHelper(int side, bool continuous, bool guardReturn, bool rememberPermission, bool prepareOnly)
        : _side(side),
          _continuous(continuous),
          _guard_return(guardReturn),
          _remember_permission(continuous && rememberPermission),
          _prepare_only(continuous && prepareOnly) {
        _sides.append(side);
        _deadline.setSingleShot(true);
        connect(&_deadline, &QTimer::timeout, this, [this] { stop(tr("Portal time limit; disarmed")); });
        _capture_limit.setSingleShot(true);
        _capture_limit.setInterval(350);
        connect(&_capture_limit, &QTimer::timeout, this,
                [this] { finish(false, tr("Capture cleanup deadline; session disconnected")); });
        _pointer_resume_limit.setSingleShot(true);
        _pointer_resume_limit.setInterval(10000);
        connect(&_pointer_resume_limit, &QTimer::timeout, this, [this] {
            if (!_stopping && !_finished && !_paused && _receiver && !_receiver->ready())
                stop(tr("EIS pointer did not return after Enable; disarmed"));
        });
        connect(&_heartbeat, &QTimer::timeout, this, [] { output({{"event", "heartbeat"}}); });
        _heartbeat.start(250);
        auto* input = new QSocketNotifier(STDIN_FILENO, QSocketNotifier::Read, this);
        connect(input, &QSocketNotifier::activated, this, [this] {
            char buffer[64];
            const auto count = ::read(STDIN_FILENO, buffer, sizeof(buffer));
            if (count <= 0) {
                stop(tr("Portal parent disconnected; disarmed"));
                return;
            }
            _input.append(buffer, int(count));
            if (_input.size() > 256) {
                stop(tr("Invalid portal command; disarmed"));
                return;
            }
            while (_input.contains('\n') && !_stopping) {
                const int end = _input.indexOf('\n');
                const auto command = _input.left(end);
                _input.remove(0, end + 1);
                if (command == "CANCEL")
                    stop(tr("Portal cancelled; disarmed"));
                else if (_continuous && command == "PAUSE")
                    pauseCapture();
                else if (_continuous && command.startsWith("CONFIG ") && _paused && !_cycle_cleanup &&
                         !_reconfiguring) {
                    const auto parts = command.split(' ');
                    bool ok = false;
                    const auto configuration = parts.value(1).toUInt(&ok);
                    QVector<int> sides;
                    bool valid = parts.size() == 3 && ok && configuration > _configuration &&
                                 configuration <= (std::numeric_limits<uint>::max() - 4u) / 4u;
                    if (parts.value(2) != "-") {
                        for (const auto& value : parts.value(2).split(',')) {
                            const int side = value.toInt(&ok);
                            if (!ok || side < 0 || side > 3 || sides.contains(side))
                                valid = false;
                            sides.append(side);
                        }
                    }
                    if (!valid || sides.size() > 2) {
                        stop(tr("Invalid portal configuration; disarmed"));
                        return;
                    }
                    _configuration = configuration;
                    _sides = sides;
                    _reconfiguring = true;
                    _capture_limit.start();  // Bound barrier replacement after Disable.
                    installBarriers();
                } else if (_continuous && _paused && !_cycle_cleanup && !_reconfiguring &&
                           (command == "RESUME" || command == "RESUME_GUARD")) {
                    _hold_requested = false;
                    _guard_return = command == "RESUME_GUARD";
                    enable();
                } else
                    stop(tr("Unexpected portal command; disarmed"));
            }
        });
    }

    void begin() {
        if (_side < 0 || _side > 3) {
            finish(false, tr("Invalid edge side"));
            return;
        }
        qDBusRegisterMetaType<CaptureZones>();
        qDBusRegisterMetaType<PortalBarrier>();
        qDBusRegisterMetaType<CapturePoint>();
        qDBusRegisterMetaType<CaptureMaps>();
        _bus_name = QStringLiteral("flow-edge-") + QUuid::createUuid().toString(QUuid::Id128);
        _bus = std::make_unique<QDBusConnection>(QDBusConnection::connectToBus(QDBusConnection::SessionBus, _bus_name));
        if (!_bus->isConnected()) {
            finish(false, tr("Desktop session bus unavailable"));
            return;
        }
        const bool subscribed =
            _bus->connect(service, {}, requestInterface, QStringLiteral("Response"), this,
                          SLOT(response(uint, QVariantMap, QDBusMessage))) &&
            _bus->connect(service, object, capture, QStringLiteral("Activated"), this,
                          SLOT(activated(QDBusObjectPath, QVariantMap))) &&
            _bus->connect(service, object, capture, QStringLiteral("ZonesChanged"), this,
                          SLOT(invalidated(QDBusObjectPath, QVariantMap))) &&
            _bus->connect(service, object, capture, QStringLiteral("Disabled"), this,
                          SLOT(invalidated(QDBusObjectPath, QVariantMap))) &&
            _bus->connect(service, object, capture, QStringLiteral("Deactivated"), this,
                          SLOT(deactivated(QDBusObjectPath, QVariantMap))) &&
            _bus->connect(service, {}, sessionInterface, QStringLiteral("Closed"), this, SLOT(closed(QDBusMessage)));
        if (!subscribed) {
            finish(false, tr("Could not subscribe to portal lifecycle"));
            return;
        }
        auto* watcher = new QDBusServiceWatcher(service, *_bus, QDBusServiceWatcher::WatchForUnregistration, this);
        connect(watcher, &QDBusServiceWatcher::serviceUnregistered, this,
                [this] { finish(false, tr("Desktop portal disappeared; disarmed")); });
        _deadline.start(120000);  // Includes user consent. UI can cancel at any point.
        call(QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("GetAll"), {capture},
             [this](const QDBusMessage& reply) {
                 const auto properties = qdbus_cast<QVariantMap>(reply.arguments().value(0));
                 if (properties.value("version").toUInt() < 1 ||
                     !(properties.value("SupportedCapabilities").toUInt() & 2)) {
                     stop(tr("Pointer InputCapture portal unavailable; no raw-motion fallback"));
                     return;
                 }
                 if (properties.value("version").toUInt() >= 2) {
                     call(capture, QStringLiteral("CreateSession2"), {QVariantMap{{"session_handle_token", token()}}},
                          [this](const QDBusMessage& reply) {
                              const auto results = qdbus_cast<QVariantMap>(reply.arguments().value(0));
                              if (!acceptSession(results))
                                  return;
                              QVariantMap options{{"capabilities", uint(2)},
                                                  {"persist_mode", uint(_remember_permission ? 2 : 0)}};
                              if (_remember_permission) {
                                  QString restore;
                                  if (!_permissions.take(&restore)) {
                                      stop(tr("Could not safely access saved portal permission; disarmed"));
                                      return;
                                  }
                                  if (!restore.isEmpty())
                                      options.insert("restore_token", restore);
                                  status(tr(
                                      "Requesting remembered pointer approval; the desktop may still ask for consent"));
                              }
                              request(QStringLiteral("Start"),
                                      {QVariant::fromValue(QDBusObjectPath(_session)), QString(), options}, 2);
                          });
                 } else {
                     if (_remember_permission)
                         status(tr("Desktop InputCapture v1: approval lasts only for this running session"));
                     request(QStringLiteral("CreateSession"),
                             {QString(), QVariantMap{{"session_handle_token", token()}, {"capabilities", uint(2)}}});
                 }
             });
    }

private slots:
    void response(uint code, const QVariantMap& results, const QDBusMessage& message) {
        if (_stopping)
            return;
        const auto method = _requests.take(message.path());
        if (method.isEmpty()) {
            // Handle a Response that precedes a nonstandard returned handle.
            if (_early.size() < 8)
                _early.insert(message.path(), message);
            return;
        }
        if (code != 0) {
            stop(tr("Portal permission/request denied or cancelled"));
            return;
        }
        if (method == "CreateSession" || method == "Start") {
            if (method == "CreateSession" && !acceptSession(results))
                return;
            if (results.value("capabilities").userType() != QMetaType::UInt ||
                results.value("capabilities").toUInt() != 2 || results.value("clipboard_enabled").toBool()) {
                stop(tr("Portal did not grant a pointer-only session"));
                return;
            }
            if (method == "Start" && _remember_permission) {
                const auto value = results.value("restore_token");
                if (value.isValid() &&
                    (value.userType() != QMetaType::QString || !PortalPermissionStore::valid(value.toString()))) {
                    stop(tr("Invalid saved portal permission response; disarmed"));
                    return;
                }
                if (!_permissions.replace(value.toString())) {
                    stop(tr("Could not safely save portal permission; disarmed"));
                    return;
                }
                status(value.isValid() ? tr("Pointer approval remembered by the desktop until revoked")
                                       : tr("Desktop did not remember approval; this session only"));
            }
            _deadline.start(10000);
            call(capture, QStringLiteral("ConnectToEIS"),
                 {QVariant::fromValue(QDBusObjectPath(_session)), QVariantMap()}, [this](const QDBusMessage& reply) {
                     const auto descriptor = qvariant_cast<QDBusUnixFileDescriptor>(reply.arguments().value(0));
                     const int fd =
                         descriptor.isValid() ? ::fcntl(descriptor.fileDescriptor(), F_DUPFD_CLOEXEC, 0) : -1;
                     _receiver = std::make_unique<EiReceiver>();
                     if (fd < 0 || !_receiver->open(fd)) {
                         stop(tr("libei receiver unavailable; install libei.so.1 or build without portal edges"));
                         return;
                     }
                     if (const int eisFd = _receiver->fd(); eisFd >= 0) {
                         _eis_notifier = std::make_unique<QSocketNotifier>(eisFd, QSocketNotifier::Read, this);
                         connect(_eis_notifier.get(), &QSocketNotifier::activated, this, &InputCaptureHelper::pump);
                         QTimer::singleShot(0, this, &InputCaptureHelper::pump);
                     } else {
                         connect(&_eis_timer, &QTimer::timeout, this, &InputCaptureHelper::pump);
                         _eis_timer.start(10);
                     }
                     request(QStringLiteral("GetZones"),
                             {QVariant::fromValue(QDBusObjectPath(_session)), QVariantMap()});
                 });
        } else if (method == "GetZones") {
            const auto zones = qdbus_cast<CaptureZones>(results.value("zones"));
            if (zones.size() != 1 || zones[0].width > uint(std::numeric_limits<int>::max()) ||
                zones[0].height > uint(std::numeric_limits<int>::max())) {
                stop(tr("Portal edges currently require exactly one screen zone"));
                return;
            }
            const auto& zone = zones[0];
            // Check inclusive QRect construction for overflow before constructing.
            if (qint64(zone.x) + zone.width > std::numeric_limits<int>::max() ||
                qint64(zone.y) + zone.height > std::numeric_limits<int>::max()) {
                stop(tr("Portal zone coordinates exceed supported bounds"));
                return;
            }
            _zone = QRect(zone.x, zone.y, int(zone.width), int(zone.height));
            if (!portalBarrier(_zone, _side) || results.value("zone_set").userType() != QMetaType::UInt) {
                stop(tr("Invalid portal screen geometry"));
                return;
            }
            _zone_set = results.value("zone_set").toUInt();
            _have_zone = true;
        } else if (method == "SetPointerBarriers") {
            const auto failed = results.value("failed_barriers");
            const bool arrayValid = failed.userType() == qMetaTypeId<QList<uint>>() ||
                                    (failed.userType() == qMetaTypeId<QDBusArgument>() &&
                                     failed.value<QDBusArgument>().currentSignature() == "au");
            if (!arrayValid || !qdbus_cast<QList<uint>>(failed).isEmpty()) {
                stop(tr("Desktop rejected the edge barrier"));
                return;
            }
            if (_reconfiguring) {
                _reconfiguring = false;
                _capture_limit.stop();
                output({{"event", "configured"}, {"configuration", QString::number(_configuration)}});
                if (_pause_after_configuration) {
                    _pause_after_configuration = false;
                    completePause();
                }
            } else if (_prepare_only) {
                _paused = true;
                _deadline.stop();
                output({{"event", "ready"}});  // Consent/EIS ready, but capture/barriers are NOT enabled.
            } else
                enable();
        }
    }

    void activated(const QDBusObjectPath& session, const QVariantMap& options) {
        if (session.path() != _session)
            return;
        if (_hold_requested && !_stopping) {
            // Activation can race an in-flight Enable and our Disable. Disable
            // implicitly releases capture; its bounded completion is the only
            // acknowledgment sent to the UI. Never report an edge/guard here.
            if (options.value("activation_id").userType() == QMetaType::UInt)
                _last_released = options.value("activation_id").toUInt();
            return;
        }
        // A second activation during cleanup must never produce a host switch.
        if (_stopping || _cycle_cleanup || _paused) {
            finish(false, tr("Unexpected reactivation during cleanup/pause"));
            return;
        }
        _capture_limit.start();
        bool idValid = false;
        const uint id = options.value("activation_id").toUInt(&idValid);
        const auto position = options.value("cursor_position");
        const bool pointValid = position.userType() == qMetaTypeId<QDBusArgument>() &&
                                position.value<QDBusArgument>().currentSignature() == "(dd)";
        const auto point = qdbus_cast<CapturePoint>(position);
        if (!_enable_requested || !options.contains("cursor_position") || !idValid ||
            options.value("activation_id").userType() != QMetaType::UInt || !pointValid ||
            options.value("barrier_id").userType() != QMetaType::UInt) {
            stop(tr("Unverified portal activation; disarmed"));
            return;
        }
        const auto barrierId = options.value("barrier_id").toUInt();
        if (_configuration) {
            const auto decodedSide = edgeSideFromPortalBarrier(_configuration, barrierId);
            if (!decodedSide || !_sides.contains(toInt(*decodedSide))) {
                stop(tr("Stale or unknown portal barrier; disarmed"));
                return;
            }
            _side = toInt(*decodedSide);
        } else if (barrierId != 1) {
            stop(tr("Unknown portal barrier; disarmed"));
            return;
        }
        _activation = id;
        // Activation can race the Enable reply; the compositor signal itself
        // proves this session became armed. Do not lose that verified event.
        if (!_armed) {
            _armed = true;
            cycleOutput({{"event", "armed"}});
        }
        if (_continuous)
            _deadline.stop();
        _candidate = portalEdgePosition(_zone, _side, QPointF(point.x, point.y));
        if (!_candidate) {
            stop(tr("Non-finite portal edge position; disarmed"));
            return;
        }
        if (_continuous)
            releaseCycle(point);
        else
            stop(tr("Compositor edge confirmed; releasing capture"), true);
    }

    void invalidated(const QDBusObjectPath& session, const QVariantMap&) {
        if (session.path() == _session && !_stopping)
            stop(tr("Portal layout/session changed; rearm manually"));
    }
    void closed(const QDBusMessage& message) {
        if (message.path() == _session && !_stopping)
            stop(tr("Portal permission/session closed; rearm manually"));
    }
    void deactivated(const QDBusObjectPath& session, const QVariantMap& options) {
        if (session.path() != _session || _stopping)
            return;
        // Release may race its matching Deactivated notification. Only that
        // exact activation is expected; unrelated deactivation stays fail-closed.
        if (_continuous && options.value("activation_id").userType() == QMetaType::UInt) {
            const auto id = options.value("activation_id").toUInt();
            if ((_cycle_cleanup && _activation && id == *_activation) || (_last_released && id == *_last_released))
                return;
        }
        stop(tr("Portal capture deactivated unexpectedly; disarmed"));
    }

private:
    using Completion = std::function<void(const QDBusMessage&)>;
    bool acceptSession(const QVariantMap& results) {
        const auto value = results.value("session_handle");
        const auto path = value.value<QDBusObjectPath>().path();
        if (value.userType() != qMetaTypeId<QDBusObjectPath>() || path.isEmpty() || path == "/") {
            stop(tr("Invalid portal session handle; disarmed"));
            return false;
        }
        _session = path;
        return true;
    }
    void enable() {
        const auto generation = ++_cycle_generation;
        _paused = false;
        _enable_requested = true;
        // Some compositors withdraw and recreate receiver devices on Disable /
        // Enable. Delivery can race the D-Bus replies. Allow a bounded churn
        // window even if the old device is still cached when Enable is sent.
        if (_continuous)
            _pointer_resume_limit.start();
        call(capture, QStringLiteral("Enable"), sessionArgs(), [this, generation](const QDBusMessage&) {
            if (generation != _cycle_generation || _cycle_cleanup || _paused)
                return;
            if (!_armed)
                cycleOutput({{"event", "armed"}});
            _armed = true;
            if (_continuous)
                _deadline.stop();
            else
                _deadline.start(40000);
        });
    }
    void completePause() {
        _capture_limit.stop();
        _pointer_resume_limit.stop();
        _deadline.stop();
        ++_cycle_generation;
        _enable_requested = _armed = _cycle_cleanup = false;
        _paused = true;
        if (_activation)
            _last_released = _activation;
        _activation.reset();
        _candidate.reset();
        _guard_return = false;
        output({{"event", "paused"}});
    }
    void pauseCapture() {
        if (_reconfiguring) {
            // Keep the barrier replacement's cleanup deadline alive. A new
            // ownership hold is acknowledged only after replacement completes.
            _hold_requested = _pause_after_configuration = true;
            ++_cycle_generation;
            return;
        }
        if (_hold_requested) {
            if (_paused && !_cycle_cleanup)
                completePause();
            return;
        }
        _hold_requested = true;
        ++_cycle_generation;  // Reject late Enable callbacks.
        _candidate.reset();
        _pointer_resume_limit.stop();
        if (_cycle_cleanup)
            return;  // Existing Release/Disable completes as PAUSE.
        if (_paused) {
            completePause();
            return;
        }
        _cycle_cleanup = true;
        _capture_limit.start();  // Even an idle Disable must finish within 350 ms.
        call(capture, QStringLiteral("Disable"), sessionArgs(), [this](const QDBusMessage&) { completePause(); });
    }
    void releaseCycle(const CapturePoint& point) {
        _cycle_cleanup = true;
        QVariantMap options{{"activation_id", *_activation}};
        if (_guard_return) {
            // A compositor suggestion, never treated as proof of cursor motion.
            // The next switch still requires a new compositor activation.
            const double marginX = std::min(32, _zone.width() / 2);
            const double marginY = std::min(32, _zone.height() / 2);
            CapturePoint inside{std::clamp(point.x, double(_zone.left()), double(_zone.right())),
                                std::clamp(point.y, double(_zone.top()), double(_zone.bottom()))};
            if (_side == 0)
                inside.x = _zone.left() + marginX;
            if (_side == 1)
                inside.x = _zone.right() - marginX;
            if (_side == 2)
                inside.y = _zone.top() + marginY;
            if (_side == 3)
                inside.y = _zone.bottom() - marginY;
            options.insert("cursor_position", QVariant::fromValue(inside));
        }
        call(capture, QStringLiteral("Release"), {QVariant::fromValue(QDBusObjectPath(_session)), options},
             [this](const QDBusMessage&) {
                 call(capture, QStringLiteral("Disable"), sessionArgs(), [this](const QDBusMessage&) {
                     if (_hold_requested) {
                         completePause();
                         return;
                     }
                     _capture_limit.stop();
                     _pointer_resume_limit.stop();
                     ++_cycle_generation;
                     _enable_requested = _armed = false;
                     _cycle_cleanup = false;
                     _paused = true;
                     _last_released = _activation;
                     _activation.reset();
                     const auto candidate = _candidate;
                     _candidate.reset();
                     if (_guard_return)
                         cycleOutput({{"event", "guarded"}});
                     else if (candidate)
                         cycleOutput({{"event", "edge"}, {"side", _side}, {"position", *candidate}});
                     _guard_return = false;
                 });
             });
    }
    static QString token() { return QStringLiteral("flow_") + QUuid::createUuid().toString(QUuid::Id128); }
    void cycleOutput(QJsonObject row) {
        if (_configuration) {
            row.insert("configuration", QString::number(_configuration));
            if (row.value("event") == "edge" || row.value("event") == "guarded") {
                if (const auto edgeSide = toEdgeSide(_side))
                    row.insert("barrierId", double(portalBarrierId(_configuration, *edgeSide)));
            }
        }
        output(std::move(row));
    }
    void installBarriers() {
        CaptureMaps barriers;
        for (const auto side : _sides) {
            const auto edgeSide = toEdgeSide(side);
            const auto barrier = portalBarrier(_zone, side);
            if (!edgeSide || !barrier) {
                stop(tr("Invalid portal barrier"));
                return;
            }
            const auto id = portalBarrierId(_configuration, *edgeSide);
            barriers.append(QVariantMap{{"barrier_id", id}, {"position", QVariant::fromValue(*barrier)}});
        }
        request(QStringLiteral("SetPointerBarriers"), {QVariant::fromValue(QDBusObjectPath(_session)), QVariantMap(),
                                                       QVariant::fromValue(barriers), _zone_set});
    }
    QVariantList sessionArgs() const { return {QVariant::fromValue(QDBusObjectPath(_session)), QVariantMap()}; }
    void status(const QString& text) { output({{"event", "status"}, {"message", text.left(1024)}}); }
    void call(const QString& interface, const QString& method, QVariantList args, Completion complete,
              const QString& path = object, bool cleanup = false) {
        if (_finished || (!cleanup && _stopping))
            return;
        auto message = QDBusMessage::createMethodCall(service, path, interface, method);
        message.setArguments(args);
        auto* pending = new QDBusPendingCallWatcher(_bus->asyncCall(message, cleanup ? 150 : 1500), this);
        connect(pending, &QDBusPendingCallWatcher::finished, this,
                [this, pending, complete = std::move(complete), cleanup](QDBusPendingCallWatcher*) {
                    const QDBusMessage reply = pending->reply();
                    pending->deleteLater();
                    if (_finished || (!cleanup && _stopping))
                        return;
                    if (reply.type() == QDBusMessage::ErrorMessage) {
                        if (cleanup) {
                            _cleanup_ok = false;
                        } else {
                            // Backend error strings can echo request options, including
                            // restore credentials. Keep diagnostics payload-free.
                            stop(tr("Portal request failed; disarmed"));
                            return;
                        }
                    }
                    complete(reply);
                });
    }
    void request(const QString& method, QVariantList args, int optionsIndex = 1) {
        const QString handleToken = token();
        auto options = args[optionsIndex].toMap();
        options.insert("handle_token", handleToken);
        args[optionsIndex] = options;
        QString sender = _bus->baseService().mid(1);
        sender.replace('.', '_');
        const QString predicted = object + "/request/" + sender + "/" + handleToken;
        _requests.insert(predicted, method);
        call(capture, method, args, [this, predicted](const QDBusMessage& reply) {
            const QString actual = reply.arguments().value(0).value<QDBusObjectPath>().path();
            if (actual.isEmpty()) {
                stop(tr("Invalid portal request handle"));
                return;
            }
            if (actual != predicted) {
                const QString kind = _requests.take(predicted);
                if (!kind.isEmpty())
                    _requests.insert(actual, kind);
                if (_early.contains(actual)) {
                    const auto early = _early.take(actual);
                    const auto values = early.arguments();
                    response(values.value(0).toUInt(), qdbus_cast<QVariantMap>(values.value(1)), early);
                }
            }
        });
    }
    void pump() {
        if (_stopping)
            return;
        bool captureStarted = false;
        if (!_receiver->pump(&captureStarted)) {
            stop(tr("EIS disconnected or pointer capabilities unavailable"));
            return;
        }
        if (captureStarted && _enable_requested && !_paused && !_capture_limit.isActive())
            _capture_limit.start();
        if (_setup && !_receiver->ready()) {
            if (!_continuous || (!_paused && !_cycle_cleanup && !_pointer_resume_limit.isActive())) {
                stop(tr("EIS pointer removed; disarmed"));
                return;
            }
            if (!_pointer_missing)
                status(tr("EIS pointer paused by compositor; consent session retained"));
            _pointer_missing = true;
        } else if (_receiver->ready() && _pointer_missing) {
            _pointer_missing = false;
            status(tr("EIS pointer available again after Enable"));
        }
        if (!_setup && _have_zone && _receiver->ready()) {
            _setup = true;
            status(_prepare_only ? tr("Pointer permission and EIS ready; capture remains disabled")
                                 : tr("Pointer permission and EIS ready; arming one compositor edge"));
            installBarriers();
        }
    }
    void stop(const QString& reason, bool confirmed = false) {
        if (_stopping || _finished)
            return;
        _stopping = true;
        _confirmed = confirmed;
        _deadline.stop();
        _pointer_resume_limit.stop();
        _eis_timer.stop();
        status(reason);
        // Bounded cleanup also handles consent cancellation racing CreateSession.
        _capture_limit.start();
        for (auto it = _requests.cbegin(); it != _requests.cend(); ++it)
            call(requestInterface, QStringLiteral("Close"), {}, [](const QDBusMessage&) {}, it.key(), true);
        if (_session.isEmpty()) {
            finish(false, reason);
            return;
        }
        auto disable = [this](const QDBusMessage&) {
            auto close = [this](const QDBusMessage&) {
                call(
                    sessionInterface, QStringLiteral("Close"), {},
                    [this](const QDBusMessage&) {
                        finish(_confirmed && _cleanup_ok, tr("Portal session closed; rearm manually"));
                    },
                    _session, true);
            };
            if (_enable_requested)
                call(capture, QStringLiteral("Disable"), sessionArgs(), close, object, true);
            else
                close(QDBusMessage());
        };
        if (_activation) {
            call(capture, QStringLiteral("Release"),
                 {QVariant::fromValue(QDBusObjectPath(_session)), QVariantMap{{"activation_id", *_activation}}},
                 disable, object, true);
        } else
            disable(QDBusMessage());
    }
    void finish(bool confirmed, const QString& reason) {
        if (_finished)
            return;
        _finished = true;
        _deadline.stop();
        _capture_limit.stop();
        _eis_timer.stop();
        _heartbeat.stop();
        _pointer_resume_limit.stop();
        _eis_notifier.reset();
        // Server-side Session.Close may already have closed EIS; no input data
        // is forwarded or injected while disposing the receiver.
        _receiver.reset();
        _bus.reset();
        if (!_bus_name.isEmpty())
            QDBusConnection::disconnectFromBus(_bus_name);
        status(reason);
        if (confirmed && _candidate && _armed)
            output({{"event", "edge"}, {"side", _side}, {"position", *_candidate}});
        QCoreApplication::exit(confirmed ? 0 : 1);
    }
    int _side;
    QVector<int> _sides;
    uint _configuration = 0;
    bool _reconfiguring = false;
    bool _pause_after_configuration = false;
    bool _continuous = false, _paused = false, _cycle_cleanup = false, _guard_return = false;
    bool _remember_permission = false;
    bool _prepare_only = false;
    bool _hold_requested = false;
    PortalPermissionStore _permissions;
    quint64 _cycle_generation = 0;
    QByteArray _input;
    QString _bus_name, _session;
    std::unique_ptr<QDBusConnection> _bus;
    std::unique_ptr<EiReceiver> _receiver;
    std::unique_ptr<QSocketNotifier> _eis_notifier;
    QTimer _deadline, _capture_limit, _heartbeat, _eis_timer, _pointer_resume_limit;
    bool _pointer_missing = false;
    QMap<QString, QString> _requests;
    QMap<QString, QDBusMessage> _early;
    QRect _zone;
    uint _zone_set = 0;
    std::optional<uint> _activation;
    std::optional<uint> _last_released;
    std::optional<double> _candidate;
    bool _have_zone = false, _setup = false, _enable_requested = false, _armed = false;
    bool _stopping = false, _finished = false, _cleanup_ok = true, _confirmed = false;
};

int runPortalEdgeHelper(int side, bool continuous, bool guardReturn, bool rememberPermission, bool prepareOnly) {
    if (const int flags = ::fcntl(STDOUT_FILENO, F_GETFL); flags >= 0)
        static_cast<void>(::fcntl(STDOUT_FILENO, F_SETFL, flags | O_NONBLOCK));
    InputCaptureHelper helper(side, continuous, guardReturn, rememberPermission, prepareOnly);
    QTimer::singleShot(0, &helper, &InputCaptureHelper::begin);
    return QCoreApplication::exec();
}

}  // namespace logi::flow::ui

#include "PortalInputCapture.moc"
