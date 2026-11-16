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
#include <QJsonDocument>
#include <QJsonObject>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLibrary>
#include <QLockFile>
#include <QSaveFile>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QUuid>
#include <QVariantMap>

#include <fcntl.h>
#include <unistd.h>

#include <cmath>
#include <algorithm>
#include <functional>
#include <limits>
#include <memory>
#include <set>

namespace logi::flow::ui {
struct CaptureZone { uint width = 0, height = 0; int x = 0, y = 0; };
struct CapturePoint { double x = 0, y = 0; };
using CaptureZones = QList<CaptureZone>;
using CaptureMaps = QList<QVariantMap>;

QDBusArgument& operator<<(QDBusArgument& a, const CaptureZone& z) {
    a.beginStructure(); a << z.width << z.height << z.x << z.y; a.endStructure(); return a;
}
const QDBusArgument& operator>>(const QDBusArgument& a, CaptureZone& z) {
    a.beginStructure(); a >> z.width >> z.height >> z.x >> z.y; a.endStructure(); return a;
}
QDBusArgument& operator<<(QDBusArgument& a, const PortalBarrier& b) {
    a.beginStructure(); a << b.x1 << b.y1 << b.x2 << b.y2; a.endStructure(); return a;
}
const QDBusArgument& operator>>(const QDBusArgument& a, PortalBarrier& b) {
    a.beginStructure(); a >> b.x1 >> b.y1 >> b.x2 >> b.y2; a.endStructure(); return a;
}
QDBusArgument& operator<<(QDBusArgument& a, const CapturePoint& p) {
    a.beginStructure(); a << p.x << p.y; a.endStructure(); return a;
}
const QDBusArgument& operator>>(const QDBusArgument& a, CapturePoint& p) {
    a.beginStructure(); a >> p.x >> p.y; a.endStructure(); return a;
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
        ::_exit(1); // OS teardown disconnects the dedicated portal sender.
}

// Restore tokens are opaque, single-use permission credentials. Never send them
// through helper stdout, arguments, environment or diagnostics. A dedicated lock
// serializes consumption/rotation, and an atomic owner-only file scopes them to
// this application's XDG config profile, independently of Flow pairing state.
class PortalPermissionStore {
public:
    bool take(QString* token) {
        const auto config = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
        if (config.isEmpty()) return false;
        const auto directory = config + QStringLiteral("/LogiOptionsLinux/portal-input-capture");
        if (QFileInfo(directory).isSymLink() || !QDir().mkpath(directory) ||
            !QFile::setPermissions(directory, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner)) return false;
        m_path = directory + QStringLiteral("/restore.json");
        m_lock = std::make_unique<QLockFile>(directory + QStringLiteral("/restore.lock"));
        m_lock->setStaleLockTime(0); // A user may legitimately spend >30 seconds in the consent dialog.
        if (!m_lock->tryLock(0)) return false;
        QFile file(m_path);
        if (!file.exists()) return true;
        if (QFileInfo(file).isSymLink() || !file.open(QIODevice::ReadOnly) || file.size() > 16384) return false;
        const auto document = QJsonDocument::fromJson(file.readAll());
        file.close();
        const auto row = document.object();
        const auto value = row.value("restore_token");
        if (row.value("version").toInt() == 1 && value.isString() && valid(value.toString()))
            *token = value.toString();
        // Remove BEFORE Start: a crash, denial or failed request must not replay
        // a consumed token. Invalid stored data instead permits normal consent.
        return QFile::remove(m_path);
    }
    bool replace(const QString& token) {
        if (!m_lock || !m_lock->isLocked()) return false;
        if (!token.isEmpty()) {
            QSaveFile file(m_path);
            const auto bytes = QJsonDocument(QJsonObject{{"version", 1}, {"restore_token", token}})
                                   .toJson(QJsonDocument::Compact);
            if (!file.open(QIODevice::WriteOnly) ||
                !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner) ||
                file.write(bytes) != bytes.size() || !file.commit()) return false;
        }
        m_lock.reset();
        return true;
    }
    static bool valid(const QString& token) { return !token.isEmpty() && token.toUtf8().size() <= 4096; }
private:
    QString m_path;
    std::unique_ptr<QLockFile> m_lock;
};

// Minimal stable receiver ABI, resolved from the optional runtime libei.so.1.
// No sender/injection symbols or direct Wayland/X11 APIs are used. Signatures
// and enum values: https://libinput.pages.freedesktop.org/libei/api/libei_8h_source.html
class EiReceiver {
public:
    ~EiReceiver() { if (m_context) m_unref(m_context); }
    bool open(int fd) {
        if (!m_library.load()) { ::close(fd); return false; }
#define EI_RESOLVE(member, symbol) \
        member = reinterpret_cast<decltype(member)>(m_library.resolve(symbol)); \
        if (!member) { ::close(fd); return false; }
        EI_RESOLVE(m_new, "ei_new_receiver")
        EI_RESOLVE(m_unref, "ei_unref")
        EI_RESOLVE(m_name, "ei_configure_name")
        EI_RESOLVE(m_setup, "ei_setup_backend_fd")
        EI_RESOLVE(m_dispatch, "ei_dispatch")
        EI_RESOLVE(m_event, "ei_get_event")
        EI_RESOLVE(m_type, "ei_event_get_type")
        EI_RESOLVE(m_seat, "ei_event_get_seat")
        EI_RESOLVE(m_device, "ei_event_get_device")
        EI_RESOLVE(m_releaseEvent, "ei_event_unref")
        EI_RESOLVE(m_seatHas, "ei_seat_has_capability")
        EI_RESOLVE(m_deviceHas, "ei_device_has_capability")
        EI_RESOLVE(m_bind, "ei_seat_bind_capabilities")
#undef EI_RESOLVE
        m_context = m_new(nullptr);
        if (!m_context) { ::close(fd); return false; }
        m_name(m_context, "Logi Flow pointer edge");
        return m_setup(m_context, fd) == 0; // libei now owns fd, even on failure.
    }
    bool pump(bool* captureStarted) {
        m_dispatch(m_context);
        for (int count = 0; count < 256; ++count) {
            void* event = m_event(m_context);
            if (!event) break;
            const int kind = m_type(event);
            bool valid = true;
            if (kind == 2 || kind == 4) { // disconnect / seat removed
                valid = false;
            } else if (kind == 3) {
                void* seat = m_seat(event);
                // Mutter requires all three pointer capabilities together.
                valid = m_seatHas(seat, 1) && m_seatHas(seat, 32) && m_seatHas(seat, 16);
                if (valid) m_bind(seat, 1, 32, 16, static_cast<void*>(nullptr));
            } else if (kind == 5) {
                void* device = m_device(event);
                if (m_deviceHas(device, 1)) m_pointers.insert(device);
            } else if (kind == 6) {
                m_pointers.erase(m_device(event));
            } else if (kind == 200) {
                *captureStarted = true;
            }
            m_releaseEvent(event); // Also acknowledges EI_EVENT_SYNC.
            if (!valid) return false;
        }
        return true;
    }
    bool ready() const { return !m_pointers.empty(); }
private:
    QLibrary m_library{QStringLiteral("libei.so.1")};
    void* m_context = nullptr;
    std::set<void*> m_pointers;
    void* (*m_new)(void*) = nullptr;
    void* (*m_unref)(void*) = nullptr;
    void (*m_name)(void*, const char*) = nullptr;
    int (*m_setup)(void*, int) = nullptr;
    void (*m_dispatch)(void*) = nullptr;
    void* (*m_event)(void*) = nullptr;
    int (*m_type)(void*) = nullptr;
    void* (*m_seat)(void*) = nullptr;
    void* (*m_device)(void*) = nullptr;
    void* (*m_releaseEvent)(void*) = nullptr;
    bool (*m_seatHas)(void*, int) = nullptr;
    bool (*m_deviceHas)(void*, int) = nullptr;
    void (*m_bind)(void*, ...) = nullptr;
};

}  // namespace

class InputCaptureHelper final : public QObject {
    Q_OBJECT
public:
    explicit InputCaptureHelper(int side, bool continuous, bool guardReturn, bool rememberPermission, bool prepareOnly)
         : m_side(side), m_continuous(continuous), m_guardReturn(guardReturn),
           m_rememberPermission(continuous && rememberPermission), m_prepareOnly(continuous && prepareOnly) {
        m_sides.append(side);
        m_deadline.setSingleShot(true);
        connect(&m_deadline, &QTimer::timeout, this, [this] { stop(tr("Portal time limit; disarmed")); });
        m_captureLimit.setSingleShot(true);
        m_captureLimit.setInterval(350);
        connect(&m_captureLimit, &QTimer::timeout, this, [this] {
            finish(false, tr("Capture cleanup deadline; session disconnected"));
        });
        m_pointerResumeLimit.setSingleShot(true);
        m_pointerResumeLimit.setInterval(10000);
        connect(&m_pointerResumeLimit, &QTimer::timeout, this, [this] {
            if (!m_stopping && !m_finished && !m_paused && m_receiver && !m_receiver->ready())
                stop(tr("EIS pointer did not return after Enable; disarmed"));
        });
        connect(&m_heartbeat, &QTimer::timeout, this, [] { output({{"event", "heartbeat"}}); });
        m_heartbeat.start(250);
        auto* input = new QSocketNotifier(STDIN_FILENO, QSocketNotifier::Read, this);
        connect(input, &QSocketNotifier::activated, this, [this] {
            char buffer[64];
            const auto count = ::read(STDIN_FILENO, buffer, sizeof(buffer));
            if (count <= 0) { stop(tr("Portal parent disconnected; disarmed")); return; }
            m_input.append(buffer, int(count));
            if (m_input.size() > 256) { stop(tr("Invalid portal command; disarmed")); return; }
            while (m_input.contains('\n') && !m_stopping) {
                const int end = m_input.indexOf('\n');
                const auto command = m_input.left(end);
                m_input.remove(0, end + 1);
                if (command == "CANCEL") stop(tr("Portal cancelled; disarmed"));
                else if (m_continuous && command == "PAUSE") pauseCapture();
                else if (m_continuous && command.startsWith("CONFIG ") && m_paused && !m_cycleCleanup &&
                         !m_reconfiguring) {
                    const auto parts = command.split(' ');
                    bool ok = false;
                    const auto configuration = parts.value(1).toUInt(&ok);
                    QVector<int> sides;
                    bool valid = parts.size() == 3 && ok && configuration > m_configuration &&
                        configuration <= (std::numeric_limits<uint>::max() - 4u) / 4u;
                    if (parts.value(2) != "-") {
                        for (const auto& value : parts.value(2).split(',')) {
                            const int side = value.toInt(&ok);
                            if (!ok || side < 0 || side > 3 || sides.contains(side)) valid = false;
                            sides.append(side);
                        }
                    }
                    if (!valid || sides.size() > 2) { stop(tr("Invalid portal configuration; disarmed")); return; }
                    m_configuration = configuration;
                    m_sides = sides;
                    m_reconfiguring = true;
                    m_captureLimit.start(); // Bound barrier replacement after Disable.
                    installBarriers();
                }
                else if (m_continuous && m_paused && !m_cycleCleanup &&
                          !m_reconfiguring &&
                          (command == "RESUME" || command == "RESUME_GUARD")) {
                    m_holdRequested = false;
                    m_guardReturn = command == "RESUME_GUARD";
                    enable();
                } else stop(tr("Unexpected portal command; disarmed"));
            }
        });
    }

    void begin() {
        if (m_side < 0 || m_side > 3) { finish(false, tr("Invalid edge side")); return; }
        qDBusRegisterMetaType<CaptureZones>();
        qDBusRegisterMetaType<PortalBarrier>();
        qDBusRegisterMetaType<CapturePoint>();
        qDBusRegisterMetaType<CaptureMaps>();
        m_busName = QStringLiteral("flow-edge-") + QUuid::createUuid().toString(QUuid::Id128);
        m_bus = std::make_unique<QDBusConnection>(QDBusConnection::connectToBus(QDBusConnection::SessionBus, m_busName));
        if (!m_bus->isConnected()) { finish(false, tr("Desktop session bus unavailable")); return; }
        const bool subscribed = m_bus->connect(service, {}, requestInterface, QStringLiteral("Response"), this,
                SLOT(response(uint,QVariantMap,QDBusMessage)))
            && m_bus->connect(service, object, capture, QStringLiteral("Activated"), this,
                SLOT(activated(QDBusObjectPath,QVariantMap)))
            && m_bus->connect(service, object, capture, QStringLiteral("ZonesChanged"), this,
                SLOT(invalidated(QDBusObjectPath,QVariantMap)))
            && m_bus->connect(service, object, capture, QStringLiteral("Disabled"), this,
                SLOT(invalidated(QDBusObjectPath,QVariantMap)))
            && m_bus->connect(service, object, capture, QStringLiteral("Deactivated"), this,
                SLOT(deactivated(QDBusObjectPath,QVariantMap)))
            && m_bus->connect(service, {}, sessionInterface, QStringLiteral("Closed"), this,
                SLOT(closed(QDBusMessage)));
        if (!subscribed) { finish(false, tr("Could not subscribe to portal lifecycle")); return; }
        auto* watcher = new QDBusServiceWatcher(service, *m_bus, QDBusServiceWatcher::WatchForUnregistration, this);
        connect(watcher, &QDBusServiceWatcher::serviceUnregistered, this, [this] {
            finish(false, tr("Desktop portal disappeared; disarmed"));
        });
        m_deadline.start(120000); // Includes user consent. UI can cancel at any point.
        call(QStringLiteral("org.freedesktop.DBus.Properties"), QStringLiteral("GetAll"), {capture},
            [this](const QDBusMessage& reply) {
                const auto properties = qdbus_cast<QVariantMap>(reply.arguments().value(0));
                if (properties.value("version").toUInt() < 1 || !(properties.value("SupportedCapabilities").toUInt() & 2)) {
                    stop(tr("Pointer InputCapture portal unavailable; no raw-motion fallback"));
                    return;
                }
                if (properties.value("version").toUInt() >= 2) {
                    call(capture, QStringLiteral("CreateSession2"), {QVariantMap{{"session_handle_token", token()}}},
                        [this](const QDBusMessage& reply) {
                            const auto results = qdbus_cast<QVariantMap>(reply.arguments().value(0));
                            if (!acceptSession(results)) return;
                            QVariantMap options{{"capabilities", uint(2)},
                                                {"persist_mode", uint(m_rememberPermission ? 2 : 0)}};
                            if (m_rememberPermission) {
                                QString restore;
                                if (!m_permissions.take(&restore)) {
                                    stop(tr("Could not safely access saved portal permission; disarmed")); return;
                                }
                                if (!restore.isEmpty()) options.insert("restore_token", restore);
                                status(tr("Requesting remembered pointer approval; the desktop may still ask for consent"));
                            }
                            request(QStringLiteral("Start"), {QVariant::fromValue(QDBusObjectPath(m_session)), QString(), options}, 2);
                        });
                } else {
                    if (m_rememberPermission)
                        status(tr("Desktop InputCapture v1: approval lasts only for this running session"));
                    request(QStringLiteral("CreateSession"), {QString(), QVariantMap{
                        {"session_handle_token", token()}, {"capabilities", uint(2)}}});
                }
            });
    }

private slots:
    void response(uint code, const QVariantMap& results, const QDBusMessage& message) {
        if (m_stopping) return;
        const auto method = m_requests.take(message.path());
        if (method.isEmpty()) {
            // Handle a Response that precedes a nonstandard returned handle.
            if (m_early.size() < 8) m_early.insert(message.path(), message);
            return;
        }
        if (code != 0) { stop(tr("Portal permission/request denied or cancelled")); return; }
        if (method == "CreateSession" || method == "Start") {
            if (method == "CreateSession" && !acceptSession(results)) return;
            if (results.value("capabilities").userType() != QMetaType::UInt ||
                results.value("capabilities").toUInt() != 2 || results.value("clipboard_enabled").toBool()) {
                stop(tr("Portal did not grant a pointer-only session")); return;
            }
            if (method == "Start" && m_rememberPermission) {
                const auto value = results.value("restore_token");
                if (value.isValid() && (value.userType() != QMetaType::QString || !PortalPermissionStore::valid(value.toString()))) {
                    stop(tr("Invalid saved portal permission response; disarmed")); return;
                }
                if (!m_permissions.replace(value.toString())) {
                    stop(tr("Could not safely save portal permission; disarmed")); return;
                }
                status(value.isValid() ? tr("Pointer approval remembered by the desktop until revoked")
                                       : tr("Desktop did not remember approval; this session only"));
            }
            m_deadline.start(10000);
            call(capture, QStringLiteral("ConnectToEIS"), {QVariant::fromValue(QDBusObjectPath(m_session)), QVariantMap()},
                [this](const QDBusMessage& reply) {
                    const auto descriptor = qvariant_cast<QDBusUnixFileDescriptor>(reply.arguments().value(0));
                    const int fd = descriptor.isValid() ? ::dup(descriptor.fileDescriptor()) : -1;
                    m_receiver = std::make_unique<EiReceiver>();
                    if (fd < 0 || !m_receiver->open(fd)) {
                        stop(tr("libei receiver unavailable; install libei.so.1 or build without portal edges")); return;
                    }
                    connect(&m_eisTimer, &QTimer::timeout, this, &InputCaptureHelper::pump);
                    m_eisTimer.start(10);
                    request(QStringLiteral("GetZones"), {QVariant::fromValue(QDBusObjectPath(m_session)), QVariantMap()});
                });
        } else if (method == "GetZones") {
            const auto zones = qdbus_cast<CaptureZones>(results.value("zones"));
            if (zones.size() != 1 || zones[0].width > uint(std::numeric_limits<int>::max())
                                  || zones[0].height > uint(std::numeric_limits<int>::max())) {
                stop(tr("Portal edges currently require exactly one screen zone")); return;
            }
            const auto& zone = zones[0];
            // Check inclusive QRect construction for overflow before constructing.
            if (qint64(zone.x) + zone.width > std::numeric_limits<int>::max()
                || qint64(zone.y) + zone.height > std::numeric_limits<int>::max()) {
                stop(tr("Portal zone coordinates exceed supported bounds")); return;
            }
            m_zone = QRect(zone.x, zone.y, int(zone.width), int(zone.height));
            if (!portalBarrier(m_zone, m_side) || results.value("zone_set").userType() != QMetaType::UInt) {
                stop(tr("Invalid portal screen geometry")); return;
            }
            m_zoneSet = results.value("zone_set").toUInt();
            m_haveZone = true;
        } else if (method == "SetPointerBarriers") {
            const auto failed = results.value("failed_barriers");
            const bool arrayValid = failed.userType() == qMetaTypeId<QList<uint>>()
                || (failed.userType() == qMetaTypeId<QDBusArgument>()
                    && failed.value<QDBusArgument>().currentSignature() == "au");
            if (!arrayValid || !qdbus_cast<QList<uint>>(failed).isEmpty()) {
                stop(tr("Desktop rejected the edge barrier")); return;
            }
            if (m_reconfiguring) {
                m_reconfiguring = false;
                m_captureLimit.stop();
                output({{"event", "configured"}, {"configuration", QString::number(m_configuration)}});
                if (m_pauseAfterConfiguration) {
                    m_pauseAfterConfiguration = false;
                    completePause();
                }
            } else if (m_prepareOnly) {
                m_paused = true;
                m_deadline.stop();
                output({{"event", "ready"}}); // Consent/EIS ready, but capture/barriers are NOT enabled.
            } else enable();
        }
    }

    void activated(const QDBusObjectPath& session, const QVariantMap& options) {
        if (session.path() != m_session) return;
        if (m_holdRequested && !m_stopping) {
            // Activation can race an in-flight Enable and our Disable. Disable
            // implicitly releases capture; its bounded completion is the only
            // acknowledgment sent to the UI. Never report an edge/guard here.
            if (options.value("activation_id").userType() == QMetaType::UInt)
                m_lastReleased = options.value("activation_id").toUInt();
            return;
        }
        // A second activation during cleanup must never produce a host switch.
        if (m_stopping || m_cycleCleanup || m_paused) { finish(false, tr("Unexpected reactivation during cleanup/pause")); return; }
        m_captureLimit.start();
        bool idValid = false;
        const uint id = options.value("activation_id").toUInt(&idValid);
        const auto position = options.value("cursor_position");
        const bool pointValid = position.userType() == qMetaTypeId<QDBusArgument>()
            && position.value<QDBusArgument>().currentSignature() == "(dd)";
        const auto point = qdbus_cast<CapturePoint>(position);
        if (!m_enableRequested || !options.contains("cursor_position") || !idValid
            || options.value("activation_id").userType() != QMetaType::UInt || !pointValid
            || options.value("barrier_id").userType() != QMetaType::UInt) {
            stop(tr("Unverified portal activation; disarmed")); return;
        }
        const auto barrierId = options.value("barrier_id").toUInt();
        if (m_configuration) {
            const auto base = m_configuration * 4u + 1u;
            if (barrierId < base || barrierId > base + 3u || !m_sides.contains(int(barrierId - base))) {
                stop(tr("Stale or unknown portal barrier; disarmed")); return;
            }
            m_side = int(barrierId - base);
        } else if (barrierId != 1) { stop(tr("Unknown portal barrier; disarmed")); return; }
        m_activation = id;
        // Activation can race the Enable reply; the compositor signal itself
        // proves this session became armed. Do not lose that verified event.
        if (!m_armed) { m_armed = true; cycleOutput({{"event", "armed"}}); }
        if (m_continuous) m_deadline.stop();
        m_candidate = portalEdgePosition(m_zone, m_side, QPointF(point.x, point.y));
        if (!m_candidate) { stop(tr("Non-finite portal edge position; disarmed")); return; }
        if (m_continuous) releaseCycle(point);
        else stop(tr("Compositor edge confirmed; releasing capture"), true);
    }

    void invalidated(const QDBusObjectPath& session, const QVariantMap&) {
        if (session.path() == m_session && !m_stopping)
            stop(tr("Portal layout/session changed; rearm manually"));
    }
    void closed(const QDBusMessage& message) {
        if (message.path() == m_session && !m_stopping)
            stop(tr("Portal permission/session closed; rearm manually"));
    }
    void deactivated(const QDBusObjectPath& session, const QVariantMap& options) {
        if (session.path() != m_session || m_stopping) return;
        // Release may race its matching Deactivated notification. Only that
        // exact activation is expected; unrelated deactivation stays fail-closed.
        if (m_continuous && options.value("activation_id").userType() == QMetaType::UInt) {
            const auto id = options.value("activation_id").toUInt();
            if ((m_cycleCleanup && m_activation && id == *m_activation) ||
                (m_lastReleased && id == *m_lastReleased)) return;
        }
        stop(tr("Portal capture deactivated unexpectedly; disarmed"));
    }

private:
    using Completion = std::function<void(const QDBusMessage&)>;
    bool acceptSession(const QVariantMap& results) {
        const auto value = results.value("session_handle");
        const auto path = value.value<QDBusObjectPath>().path();
        if (value.userType() != qMetaTypeId<QDBusObjectPath>() || path.isEmpty() || path == "/") {
            stop(tr("Invalid portal session handle; disarmed")); return false;
        }
        m_session = path;
        return true;
    }
    void enable() {
        const auto generation = ++m_cycleGeneration;
        m_paused = false;
        m_enableRequested = true;
        // Some compositors withdraw and recreate receiver devices on Disable /
        // Enable. Delivery can race the D-Bus replies. Allow a bounded churn
        // window even if the old device is still cached when Enable is sent.
        if (m_continuous) m_pointerResumeLimit.start();
        call(capture, QStringLiteral("Enable"), sessionArgs(), [this, generation](const QDBusMessage&) {
            if (generation != m_cycleGeneration || m_cycleCleanup || m_paused) return;
            if (!m_armed) cycleOutput({{"event", "armed"}});
            m_armed = true;
            if (m_continuous) m_deadline.stop();
            else m_deadline.start(40000);
        });
    }
    void completePause() {
        m_captureLimit.stop();
        m_pointerResumeLimit.stop();
        m_deadline.stop();
        ++m_cycleGeneration;
        m_enableRequested = m_armed = m_cycleCleanup = false;
        m_paused = true;
        if (m_activation) m_lastReleased = m_activation;
        m_activation.reset();
        m_candidate.reset();
        m_guardReturn = false;
        output({{"event", "paused"}});
    }
    void pauseCapture() {
        if (m_reconfiguring) {
            // Keep the barrier replacement's cleanup deadline alive. A new
            // ownership hold is acknowledged only after replacement completes.
            m_holdRequested = m_pauseAfterConfiguration = true;
            ++m_cycleGeneration;
            return;
        }
        if (m_holdRequested) {
            if (m_paused && !m_cycleCleanup) completePause();
            return;
        }
        m_holdRequested = true;
        ++m_cycleGeneration; // Reject late Enable callbacks.
        m_candidate.reset();
        m_pointerResumeLimit.stop();
        if (m_cycleCleanup) return; // Existing Release/Disable completes as PAUSE.
        if (m_paused) { completePause(); return; }
        m_cycleCleanup = true;
        m_captureLimit.start(); // Even an idle Disable must finish within 350 ms.
        call(capture, QStringLiteral("Disable"), sessionArgs(), [this](const QDBusMessage&) {
            completePause();
        });
    }
    void releaseCycle(const CapturePoint& point) {
        m_cycleCleanup = true;
        QVariantMap options{{"activation_id", *m_activation}};
        if (m_guardReturn) {
            // A compositor suggestion, never treated as proof of cursor motion.
            // The next switch still requires a new compositor activation.
            const double marginX = std::min(32, m_zone.width() / 2);
            const double marginY = std::min(32, m_zone.height() / 2);
            CapturePoint inside{std::clamp(point.x, double(m_zone.left()), double(m_zone.right())),
                                std::clamp(point.y, double(m_zone.top()), double(m_zone.bottom()))};
            if (m_side == 0) inside.x = m_zone.left() + marginX;
            if (m_side == 1) inside.x = m_zone.right() - marginX;
            if (m_side == 2) inside.y = m_zone.top() + marginY;
            if (m_side == 3) inside.y = m_zone.bottom() - marginY;
            options.insert("cursor_position", QVariant::fromValue(inside));
        }
        call(capture, QStringLiteral("Release"), {QVariant::fromValue(QDBusObjectPath(m_session)), options},
            [this](const QDBusMessage&) {
                call(capture, QStringLiteral("Disable"), sessionArgs(), [this](const QDBusMessage&) {
                    if (m_holdRequested) { completePause(); return; }
                    m_captureLimit.stop();
                    m_pointerResumeLimit.stop();
                    ++m_cycleGeneration;
                    m_enableRequested = m_armed = false;
                    m_cycleCleanup = false;
                    m_paused = true;
                    m_lastReleased = m_activation;
                    m_activation.reset();
                    const auto candidate = m_candidate;
                    m_candidate.reset();
                    if (m_guardReturn) cycleOutput({{"event", "guarded"}});
                    else if (candidate) cycleOutput({{"event", "edge"}, {"side", m_side}, {"position", *candidate}});
                    m_guardReturn = false;
                });
            });
    }
    static QString token() { return QStringLiteral("flow_") + QUuid::createUuid().toString(QUuid::Id128); }
    void cycleOutput(QJsonObject row) {
        if (m_configuration) {
            row.insert("configuration", QString::number(m_configuration));
            if (row.value("event") == "edge" || row.value("event") == "guarded")
                row.insert("barrierId", double(m_configuration * 4u + uint(m_side) + 1u));
        }
        output(std::move(row));
    }
    void installBarriers() {
        CaptureMaps barriers;
        for (const auto side : m_sides) {
            const auto barrier = portalBarrier(m_zone, side);
            if (!barrier) { stop(tr("Invalid portal barrier")); return; }
            const auto id = m_configuration ? m_configuration * 4u + uint(side) + 1u : 1u;
            barriers.append(QVariantMap{{"barrier_id", id}, {"position", QVariant::fromValue(*barrier)}});
        }
        request(QStringLiteral("SetPointerBarriers"), {QVariant::fromValue(QDBusObjectPath(m_session)),
            QVariantMap(), QVariant::fromValue(barriers), m_zoneSet});
    }
    QVariantList sessionArgs() const { return {QVariant::fromValue(QDBusObjectPath(m_session)), QVariantMap()}; }
    void status(const QString& text) { output({{"event", "status"}, {"message", text.left(1024)}}); }
    void call(const QString& interface, const QString& method, QVariantList args, Completion complete,
              const QString& path = object, bool cleanup = false) {
        if (m_finished || (!cleanup && m_stopping)) return;
        auto message = QDBusMessage::createMethodCall(service, path, interface, method);
        message.setArguments(args);
        auto* pending = new QDBusPendingCallWatcher(m_bus->asyncCall(message, cleanup ? 150 : 1500), this);
        connect(pending, &QDBusPendingCallWatcher::finished, this,
            [this, pending, complete = std::move(complete), cleanup](QDBusPendingCallWatcher*) {
                const QDBusMessage reply = pending->reply();
                pending->deleteLater();
                if (m_finished || (!cleanup && m_stopping)) return;
                if (reply.type() == QDBusMessage::ErrorMessage) {
                    if (cleanup) {
                        m_cleanupOk = false;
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
        auto options = args[optionsIndex].toMap(); options.insert("handle_token", handleToken); args[optionsIndex] = options;
        QString sender = m_bus->baseService().mid(1); sender.replace('.', '_');
        const QString predicted = object + "/request/" + sender + "/" + handleToken;
        m_requests.insert(predicted, method);
        call(capture, method, args, [this, predicted](const QDBusMessage& reply) {
            const QString actual = reply.arguments().value(0).value<QDBusObjectPath>().path();
            if (actual.isEmpty()) { stop(tr("Invalid portal request handle")); return; }
            if (actual != predicted) {
                const QString kind = m_requests.take(predicted);
                if (!kind.isEmpty()) m_requests.insert(actual, kind);
                if (m_early.contains(actual)) {
                    const auto early = m_early.take(actual);
                    const auto values = early.arguments();
                    response(values.value(0).toUInt(), qdbus_cast<QVariantMap>(values.value(1)), early);
                }
            }
        });
    }
    void pump() {
        if (m_stopping) return;
        bool captureStarted = false;
        if (!m_receiver->pump(&captureStarted)) { stop(tr("EIS disconnected or pointer capabilities unavailable")); return; }
        if (captureStarted && m_enableRequested && !m_paused && !m_captureLimit.isActive()) m_captureLimit.start();
        if (m_setup && !m_receiver->ready()) {
            if (!m_continuous || (!m_paused && !m_cycleCleanup && !m_pointerResumeLimit.isActive())) {
                stop(tr("EIS pointer removed; disarmed")); return;
            }
            if (!m_pointerMissing)
                status(tr("EIS pointer paused by compositor; consent session retained"));
            m_pointerMissing = true;
        } else if (m_receiver->ready() && m_pointerMissing) {
            m_pointerMissing = false;
            status(tr("EIS pointer available again after Enable"));
        }
        if (!m_setup && m_haveZone && m_receiver->ready()) {
            m_setup = true;
            status(m_prepareOnly ? tr("Pointer permission and EIS ready; capture remains disabled")
                                 : tr("Pointer permission and EIS ready; arming one compositor edge"));
            installBarriers();
        }
    }
    void stop(const QString& reason, bool confirmed = false) {
        if (m_stopping || m_finished) return;
        m_stopping = true;
        m_confirmed = confirmed;
        m_deadline.stop();
        m_pointerResumeLimit.stop();
        m_eisTimer.stop();
        status(reason);
        // Bounded cleanup also handles consent cancellation racing CreateSession.
        m_captureLimit.start();
        for (auto it = m_requests.cbegin(); it != m_requests.cend(); ++it)
            call(requestInterface, QStringLiteral("Close"), {}, [](const QDBusMessage&) {}, it.key(), true);
        if (m_session.isEmpty()) { finish(false, reason); return; }
        auto disable = [this](const QDBusMessage&) {
            auto close = [this](const QDBusMessage&) {
                call(sessionInterface, QStringLiteral("Close"), {}, [this](const QDBusMessage&) {
                    finish(m_confirmed && m_cleanupOk, tr("Portal session closed; rearm manually"));
                }, m_session, true);
            };
            if (m_enableRequested)
                call(capture, QStringLiteral("Disable"), sessionArgs(), close, object, true);
            else close(QDBusMessage());
        };
        if (m_activation) {
            call(capture, QStringLiteral("Release"), {QVariant::fromValue(QDBusObjectPath(m_session)),
                QVariantMap{{"activation_id", *m_activation}}}, disable, object, true);
        } else disable(QDBusMessage());
    }
    void finish(bool confirmed, const QString& reason) {
        if (m_finished) return;
        m_finished = true;
        m_deadline.stop(); m_captureLimit.stop(); m_eisTimer.stop(); m_heartbeat.stop();
        m_pointerResumeLimit.stop();
        // Server-side Session.Close may already have closed EIS; no input data
        // is forwarded or injected while disposing the receiver.
        m_receiver.reset();
        m_bus.reset();
        if (!m_busName.isEmpty()) QDBusConnection::disconnectFromBus(m_busName);
        status(reason);
        if (confirmed && m_candidate && m_armed)
            output({{"event", "edge"}, {"side", m_side}, {"position", *m_candidate}});
        QCoreApplication::exit(confirmed ? 0 : 1);
    }
    int m_side;
    QVector<int> m_sides;
    uint m_configuration = 0;
    bool m_reconfiguring = false;
    bool m_pauseAfterConfiguration = false;
    bool m_continuous = false, m_paused = false, m_cycleCleanup = false, m_guardReturn = false;
    bool m_rememberPermission = false;
    bool m_prepareOnly = false;
    bool m_holdRequested = false;
    PortalPermissionStore m_permissions;
    quint64 m_cycleGeneration = 0;
    QByteArray m_input;
    QString m_busName, m_session;
    std::unique_ptr<QDBusConnection> m_bus;
    std::unique_ptr<EiReceiver> m_receiver;
    QTimer m_deadline, m_captureLimit, m_heartbeat, m_eisTimer, m_pointerResumeLimit;
    bool m_pointerMissing = false;
    QMap<QString, QString> m_requests;
    QMap<QString, QDBusMessage> m_early;
    QRect m_zone;
    uint m_zoneSet = 0;
    std::optional<uint> m_activation;
    std::optional<uint> m_lastReleased;
    std::optional<double> m_candidate;
    bool m_haveZone = false, m_setup = false, m_enableRequested = false, m_armed = false;
    bool m_stopping = false, m_finished = false, m_cleanupOk = true, m_confirmed = false;
};

int runPortalEdgeHelper(int side, bool continuous, bool guardReturn, bool rememberPermission, bool prepareOnly) {
    ::fcntl(STDOUT_FILENO, F_SETFL, ::fcntl(STDOUT_FILENO, F_GETFL) | O_NONBLOCK);
    InputCaptureHelper helper(side, continuous, guardReturn, rememberPermission, prepareOnly);
    QTimer::singleShot(0, &helper, &InputCaptureHelper::begin);
    return QCoreApplication::exec();
}

}  // namespace logi::flow::ui

#include "PortalInputCapture.moc"
