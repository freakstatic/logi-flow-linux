#include "logi/flow/ui/PortalClipboard.hpp"

#include "logi/flow/ui/PortalPermissionStore.hpp"

#include <QDebug>
#include <QPointer>
#include <QTimer>

#ifdef LOGI_FLOW_HAVE_CLIPBOARD_PORTAL
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusServiceWatcher>
#include <QDBusUnixFileDescriptor>
#include <QMap>
#include <QSocketNotifier>
#include <QUuid>
#include <QVariantMap>

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <pthread.h>
#include <utility>

namespace logi::flow::ui {
namespace {
const QString service = QStringLiteral("org.freedesktop.portal.Desktop");
const QString object = QStringLiteral("/org/freedesktop/portal/desktop");
const QString remote = QStringLiteral("org.freedesktop.portal.RemoteDesktop");
const QString clipboard = QStringLiteral("org.freedesktop.portal.Clipboard");
const QString requestInterface = QStringLiteral("org.freedesktop.portal.Request");
const QString sessionInterface = QStringLiteral("org.freedesktop.portal.Session");
constexpr int transferLimit{2 * 1024 * 1024};
constexpr size_t maxConcurrentTransfers{16};

QDBusUnixFileDescriptor replyDescriptor(const QDBusMessage& reply) {
    if (reply.type() == QDBusMessage::ErrorMessage || reply.arguments().isEmpty())
        return {};
    return qvariant_cast<QDBusUnixFileDescriptor>(reply.arguments().front());
}

void trace(const char* stage) {
    if (qEnvironmentVariableIntValue("LOGI_FLOW_CLIPBOARD_DIAGNOSTICS") == 1)
        qInfo() << "clipboard portal stage=" << stage;
}

ssize_t pipeWrite(int fd, const char* bytes, size_t size) {
    sigset_t block{};
    sigset_t old{};
    sigset_t pending{};
    sigemptyset(&block);
    sigaddset(&block, SIGPIPE);
    if (pthread_sigmask(SIG_BLOCK, &block, &old) != 0)
        return -1;
    sigpending(&pending);
    const bool wasPending = sigismember(&pending, SIGPIPE);
    const auto result = ::write(fd, bytes, size);
    const int error = errno;
    if (result < 0 && error == EPIPE && !wasPending) {
        timespec immediate{};
        while (sigtimedwait(&block, nullptr, &immediate) < 0 && errno == EINTR) {
        }
    }
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
    errno = error;
    return result;
}

class FdTransfer final : public QObject {
public:
    using Completion = std::function<void(bool, QByteArray)>;
    FdTransfer(int fd, bool writing, QByteArray bytes, QObject* parent, Completion complete)
        : QObject(parent), _fd(fd), _writing(writing), _bytes(std::move(bytes)), _complete(std::move(complete)) {
        const int flags = fcntl(fd, F_GETFL);
        if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
            QTimer::singleShot(0, this, [this] { finish(false); });
            return;
        }
        _notifier = new QSocketNotifier(fd, writing ? QSocketNotifier::Write : QSocketNotifier::Read, this);
        connect(_notifier, &QSocketNotifier::activated, this, [this] { pump(); });
        QTimer::singleShot(5000, this, [this] { finish(false); });
        QTimer::singleShot(0, this, [this] { pump(); });
    }
    ~FdTransfer() override {
        if (_fd >= 0)
            ::close(_fd);
    }
    void cancel() { finish(false); }

private:
    void pump() {
        if (_fd < 0)
            return;
        for (int turn = 0; turn < 32; ++turn) {
            if (_writing && _offset == _bytes.size()) {
                finish(true);
                return;
            }
            char buffer[16384];
            const auto size =
                _writing ? pipeWrite(_fd, _bytes.constData() + _offset,
                                     static_cast<size_t>(std::min<qsizetype>(sizeof(buffer), _bytes.size() - _offset)))
                         : ::read(_fd, buffer, sizeof(buffer));
            if (size < 0) {
                if (errno == EINTR)
                    continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK)
                    return;
                finish(false);
                return;
            }
            if (size == 0) {
                finish(!_writing);
                return;
            }
            if (_writing)
                _offset += static_cast<int>(size);
            else {
                if (size > transferLimit - _bytes.size()) {
                    finish(false);
                    return;
                }
                _bytes.append(buffer, static_cast<int>(size));
            }
        }
    }
    void finish(bool success) {
        if (_fd < 0)
            return;
        if (_notifier)
            _notifier->setEnabled(false);
        ::close(std::exchange(_fd, -1));
        auto complete = std::move(_complete);
        deleteLater();
        complete(success, std::move(_bytes));
    }
    int _fd;
    bool _writing;
    QByteArray _bytes;
    int _offset{0};
    QSocketNotifier* _notifier{nullptr};
    Completion _complete;
};
}

class PortalClipboardPrivate final : public QObject {
    Q_OBJECT
public:
    explicit PortalClipboardPrivate(PortalClipboard* owner) : q(owner) {
        deadline.setSingleShot(true);
        connect(&deadline, &QTimer::timeout, this,
                [this] { stop(tr("Clipboard approval timed out — enable to retry")); });
    }
    ~PortalClipboardPrivate() override { stop(QString(), false); }

    void message(const QString& text) {
        description = text;
        emit q->statusChanged();
    }
    void call(const QString& interface, const QString& method, const QVariantList& args,
              std::function<void(const QDBusMessage&)> complete, const QString& path = object) {
        if (!bus)
            return;
        const auto epoch = generation;
        auto request = QDBusMessage::createMethodCall(service, path, interface, method);
        request.setArguments(args);
        auto* watcher = new QDBusPendingCallWatcher(bus->asyncCall(request, 5000), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this,
                [this, epoch, complete = std::move(complete)](QDBusPendingCallWatcher* w) {
                    const QDBusMessage reply = w->reply();
                    w->deleteLater();
                    if (epoch == generation)
                        complete(reply);
                });
    }
    void request(const QString& method, QVariantList args, std::function<void(QVariantMap)> complete) {
        if (!bus)
            return;
        const auto token = QStringLiteral("clip_") + QUuid::createUuid().toString(QUuid::Id128);
        auto sender = bus->baseService().mid(1);
        sender.replace('.', '_');
        requestPath = QStringLiteral("/org/freedesktop/portal/desktop/request/") + sender + '/' + token;
        auto options = args.takeLast().toMap();
        options.insert("handle_token", token);
        args.append(options);
        response = std::move(complete);
        if (!bus->connect(service, requestPath, requestInterface, "Response", this,
                          SLOT(onResponse(uint, QVariantMap)))) {
            stop(tr("Clipboard portal response subscription failed"));
            return;
        }
        const auto expected = requestPath;
        call(remote, method, args, [this, expected](const QDBusMessage& reply) {
            if (reply.type() == QDBusMessage::ErrorMessage || reply.arguments().size() != 1 ||
                qvariant_cast<QDBusObjectPath>(reply.arguments().front()).path() != expected)
                stop(tr("Clipboard portal request failed — enable to retry"));
        });
    }
    void start() {
        if (wanted)
            return;
        wanted = true;
        ++generation;
        connectionName = QStringLiteral("logi-clipboard-") + QUuid::createUuid().toString(QUuid::Id128);
        bus = std::make_unique<QDBusConnection>(
            QDBusConnection::connectToBus(QDBusConnection::SessionBus, connectionName));
        if (!bus->isConnected() ||
            !bus->connectionCapabilities().testFlag(QDBusConnection::UnixFileDescriptorPassing)) {
            stop(tr("Clipboard portal requires a session bus with file-descriptor support"));
            return;
        }
        serviceWatcher = new QDBusServiceWatcher(service, *bus, QDBusServiceWatcher::WatchForOwnerChange, this);
        connect(serviceWatcher, &QDBusServiceWatcher::serviceOwnerChanged, this,
                [this] { stop(tr("Clipboard portal restarted — enable to retry")); });
        bus->connect(service, object, clipboard, "SelectionOwnerChanged", this,
                     SLOT(onOwner(QDBusObjectPath, QVariantMap)));
        bus->connect(service, object, clipboard, "SelectionTransfer", this,
                     SLOT(onTransfer(QDBusObjectPath, QString, uint)));
        message(tr("Requesting separate clipboard approval (no input or screen access)"));
        deadline.start(90000);
        const auto token = QStringLiteral("clipboard_") + QUuid::createUuid().toString(QUuid::Id128);
        auto sender = bus->baseService().mid(1);
        sender.replace('.', '_');
        session = QStringLiteral("/org/freedesktop/portal/desktop/session/") + sender + '/' + token;
        request("CreateSession", {QVariantMap{{"session_handle_token", token}}}, [this](const QVariantMap& result) {
            if (result.value("session_handle").toString() != session ||
                !bus->connect(service, session, sessionInterface, "Closed", this, SLOT(onClosed()))) {
                stop(tr("Invalid clipboard session"));
                return;
            }
            selectClipboardOnly();
        });
    }
    void stop(const QString& text, bool notify = true) {
        ++generation;
        ++selectionGeneration;
        wanted = active = remembered = false;
        setting = accepted = owner = false;
        snapshot.reset();
        initialOwner.reset();
        queuedOwner.reset();
        readPending = false;
        source.clear();
        deadline.stop();
        response = {};
        permissions.release();
        if (serviceWatcher) {
            serviceWatcher->disconnect(this);
            serviceWatcher->deleteLater();
        }
        serviceWatcher = nullptr;

        if (bus) {
            if (!session.isEmpty()) {
                auto close = QDBusMessage::createMethodCall(service, session, sessionInterface, "Close");
                close.setAutoStartService(false);
                bus->send(close);
            }
            bus.reset();
            QDBusConnection::disconnectFromBus(connectionName);
        }
        session.clear();
        requestPath.clear();
        const auto pending = transfers;
        transfers.clear();
        for (const auto& transfer : pending)
            if (transfer)
                transfer->cancel();
        pendingWrites = 0;
        auto complete = std::move(confirmation);
        if (complete)
            complete(false);
        trace("session-stopped");
        if (notify)
            message(text);
    }
    bool apply(ClipboardSnapshot value, QMap<QString, QByteArray> formats) {
        if (!ready() || setting)
            return false;
        snapshot = std::move(value);
        source = std::move(formats);
        setting = true;
        accepted = owner = false;
        const auto selection = ++selectionGeneration;
        call(clipboard, "SetSelection", {sessionHandle(), QVariantMap{{"mime_types", QStringList(source.keys())}}},
             [this, selection](const QDBusMessage& reply) {
                 if (selection != selectionGeneration)
                     return;
                 if (reply.type() == QDBusMessage::ErrorMessage) {
                     stop(tr("Desktop rejected clipboard selection — enable to retry"));
                     return;
                 }
                 accepted = true;
                 finishConfirmation();
             });
        const auto epoch = generation;
        QTimer::singleShot(3000, this, [this, epoch, selection] {
            if (generation == epoch && selectionGeneration == selection && setting)
                stop(tr("Clipboard ownership was not confirmed — enable to retry"));
        });
        return true;
    }
    bool ready() const { return active && snapshot.has_value(); }
    void finishConfirmation() {
        if (!setting || !accepted || !owner || !confirmation)
            return;
        setting = false;
        trace("selection-confirmed");
        auto complete = std::move(confirmation);
        complete(true);
    }
    void confirm(std::function<void(bool)> complete) {
        if (!active || !setting || confirmation) {
            complete(false);
            return;
        }
        confirmation = std::move(complete);
        finishConfirmation();
    }

public slots:
    void onResponse(uint code, const QVariantMap& result) {
        if (!response || !bus)
            return;
        bus->disconnect(service, requestPath, requestInterface, "Response", this, SLOT(onResponse(uint, QVariantMap)));
        requestPath.clear();
        auto complete = std::move(response);
        if (code != 0) {
            stop(tr("Clipboard approval denied or canceled — enable to retry"));
            return;
        }
        complete(result);
    }
    void onClosed() { stop(tr("Clipboard permission ended — enable to retry")); }
    void onOwner(const QDBusObjectPath& handle, const QVariantMap& options) {
        if (handle.path() != session || !wanted)
            return;
        if (!active) {
            initialOwner = options;
            return;
        }
        owner = options.value("session_is_owner").toBool();
        if (owner) {
            finishConfirmation();
            return;
        }
        const auto selection = ++selectionGeneration;
        setting = accepted = false;
        source.clear();
        snapshot.reset();
        auto complete = std::move(confirmation);
        if (complete)
            complete(false);
        trace("external-owner");
        if (readPending) {
            queuedOwner = options;
            return;
        }
        const auto types = qdbus_cast<QStringList>(options.value("mime_types"));
        QString type;
        for (const auto& preferred : {QStringLiteral("text/uri-list"), QStringLiteral("x-special/gnome-copied-files"),
                                      QStringLiteral("text/plain;charset=utf-8"), QStringLiteral("text/plain")}) {
            if (types.contains(preferred)) {
                type = preferred;
                break;
            }
        }
        if (type.isEmpty()) {
            snapshot = ClipboardSnapshot{};
            if (active)
                emit q->localChanged();
            return;
        }
        readPending = true;
        call(clipboard, "SelectionRead", {QVariant::fromValue(handle), type},
             [this, selection, type](const QDBusMessage& reply) {
                 readPending = false;
                 if (queuedOwner) {
                     const auto options = std::exchange(queuedOwner, std::nullopt);
                     onOwner(QDBusObjectPath(session), *options);
                     return;
                 }
                 if (selection != selectionGeneration)
                     return;
                 const auto descriptor = replyDescriptor(reply);
                 if (!descriptor.isValid()) {
                     message(tr("Local clipboard read failed; waiting for a new selection"));
                     return;
                 }
                 startTransfer(descriptor, false, {}, [this, selection, type](bool ok, const QByteArray& bytes) {
                     if (selection != selectionGeneration)
                         return;
                     if (!ok) {
                         message(tr("Local clipboard read failed or exceeded its bound"));
                         return;
                     }
                     ClipboardSnapshot value;
                     if (type == "text/uri-list" || type == "x-special/gnome-copied-files") {
                         const auto lines = bytes.split('\n');
                         for (int i = type == "x-special/gnome-copied-files" ? 1 : 0; i < lines.size(); ++i) {
                             const auto line = lines[i].trimmed();
                             if (!line.isEmpty() && !line.startsWith('#'))
                                 value.urls.append(QUrl::fromEncoded(line));
                         }

                     } else
                         value.text = bytes;
                     snapshot = std::move(value);
                     trace("local-selection-ready");
                     if (active)
                         emit q->localChanged();
                     message(remembered ? tr("Background clipboard approved (remembered)")
                                        : tr("Background clipboard approved"));
                 });
             });
    }
    void onTransfer(const QDBusObjectPath& handle, const QString& type, uint serial) {
        if (handle.path() != session || !active)
            return;
        pruneTransfers();
        if (!owner || !source.contains(type) || transfers.size() + pendingWrites >= maxConcurrentTransfers) {
            writeDone(serial, false);
            return;
        }
        const auto bytes = source.value(type);
        ++pendingWrites;
        call(clipboard, "SelectionWrite", {QVariant::fromValue(handle), serial},
             [this, serial, bytes](const QDBusMessage& reply) {
                 --pendingWrites;
                 const auto descriptor = replyDescriptor(reply);
                 if (!descriptor.isValid()) {
                     writeDone(serial, false);
                     return;
                 }
                 startTransfer(descriptor, true, bytes,
                               [this, serial](bool ok, const QByteArray&) { writeDone(serial, ok); });
             });
    }

private:
    QVariant sessionHandle() const { return QVariant::fromValue(QDBusObjectPath(session)); }

    void selectClipboardOnly() {
        QVariantMap options{{"types", 0U}, {"persist_mode", 2U}};
        QString restore;
        if (!permissions.take(&restore)) {
            stop(tr("Could not safely access saved clipboard permission"));
            return;
        }
        if (!restore.isEmpty())
            options.insert("restore_token", restore);
        request("SelectDevices", {sessionHandle(), options}, [this](const QVariantMap&) { requestClipboard(); });
    }
    void requestClipboard() {
        call(clipboard, "RequestClipboard", {sessionHandle(), QVariantMap{}}, [this](const QDBusMessage& reply) {
            if (reply.type() == QDBusMessage::ErrorMessage) {
                stop(tr("Clipboard-only portal access is unsupported"));
                return;
            }
            startSession();
        });
    }
    void startSession() {
        request("Start", {sessionHandle(), QString(), QVariantMap{}}, [this](const QVariantMap& result) {
            if (!result.contains("devices") || result.value("devices").toUInt() != 0 ||
                !result.value("clipboard_enabled").toBool() || result.contains("streams")) {
                stop(tr("Clipboard-only approval was not granted"));
                return;
            }
            const auto restoreValue = result.value("restore_token");
            if (restoreValue.isValid() && (restoreValue.userType() != QMetaType::QString ||
                                           !PortalPermissionStore::valid(restoreValue.toString()))) {
                stop(tr("Invalid saved clipboard permission response"));
                return;
            }
            if (!permissions.replace(restoreValue.toString())) {
                stop(tr("Could not safely save clipboard permission"));
                return;
            }
            deadline.stop();
            active = true;
            remembered = restoreValue.isValid();
            trace("approval-granted");
            message(remembered ? tr("Background clipboard approved (remembered)")
                               : tr("Background clipboard approved"));
            if (initialOwner) {
                const auto options = std::exchange(initialOwner, std::nullopt);
                onOwner(QDBusObjectPath(session), *options);
            }
        });
    }
    void pruneTransfers() {
        std::erase_if(transfers, [](const auto& p) { return p.isNull(); });
    }
    void writeDone(uint serial, bool success) {
        call(clipboard, "SelectionWriteDone", {sessionHandle(), serial, success}, [](const QDBusMessage&) {});
    }
    void startTransfer(const QDBusUnixFileDescriptor& descriptor, bool writing, QByteArray bytes,
                       std::function<void(bool, const QByteArray&)> complete) {
        pruneTransfers();
        const int fd = fcntl(descriptor.fileDescriptor(), F_DUPFD_CLOEXEC, 0);
        if (fd < 0 || transfers.size() >= maxConcurrentTransfers) {
            if (fd >= 0)
                ::close(fd);
            complete(false, {});
            return;
        }
        auto* transfer = new FdTransfer(fd, writing, std::move(bytes), this, std::move(complete));
        transfers.emplace_back(transfer);
    }

public:
    PortalClipboard* q;
    std::unique_ptr<QDBusConnection> bus;
    QDBusServiceWatcher* serviceWatcher{nullptr};
    QString connectionName, session, requestPath;
    QString description = tr("Background clipboard needs separate desktop approval");
    QTimer deadline;
    bool wanted{false}, active{false}, remembered{false}, setting{false}, accepted{false}, owner{false};
    quint64 generation{0}, selectionGeneration{0};
    std::optional<ClipboardSnapshot> snapshot;
    std::optional<QVariantMap> initialOwner;
    std::optional<QVariantMap> queuedOwner;
    bool readPending{false};
    size_t pendingWrites{0};
    QMap<QString, QByteArray> source;
    std::function<void(QVariantMap)> response;
    std::function<void(bool)> confirmation;
    std::vector<QPointer<FdTransfer>> transfers;
    PortalPermissionStore permissions{QStringLiteral("portal-clipboard")};
};

PortalClipboard::PortalClipboard(QObject* parent)
    : QObject(parent), _private(std::make_unique<PortalClipboardPrivate>(this)) {
}
PortalClipboard::~PortalClipboard() = default;
bool PortalClipboard::compiledIn() {
    return true;
}
void PortalClipboard::start() {
    _private->start();
}
void PortalClipboard::stop() {
    _private->stop(tr("Background clipboard off — enable for separate approval"));
}
bool PortalClipboard::requested() const {
    return _private->wanted;
}
bool PortalClipboard::approvalPending() const {
    return _private->wanted && !_private->active;
}
QString PortalClipboard::status() const {
    return _private->description;
}
ClipboardAccess PortalClipboard::access() {
    const QPointer<PortalClipboardPrivate> d(_private.get());
    return {
        .read = [d]() -> std::optional<ClipboardSnapshot> { return d ? d->snapshot : std::nullopt; },
        .applyText =
            [d](const QString& text) {
                const auto bytes = text.toUtf8();
                return d && d->apply({{}, bytes}, {{"text/plain;charset=utf-8", bytes}, {"text/plain", bytes}});
            },
        .applyFiles =
            [d](const QList<QUrl>& urls) {
                QByteArray uris;
                for (const auto& url : urls)
                    uris += url.toEncoded() + "\r\n";
                return d &&
                       d->apply({urls, {}}, {{"text/uri-list", uris},
                                             {"x-special/gnome-copied-files", gnomeCopiedFilesClipboardData(urls)}});
            },
        .canApplyRemote = [d] { return d && d->ready(); },
        .confirmApplication =
            [d](std::function<void(bool)> complete) {
                if (d)
                    d->confirm(std::move(complete));
                else
                    complete(false);
            },
        .authoritativeLocalChanges = true,
    };
}
}
#include "PortalClipboard.moc"
#else
namespace logi::flow::ui {
class PortalClipboardPrivate {};
PortalClipboard::PortalClipboard(QObject* parent) : QObject(parent) {
}
PortalClipboard::~PortalClipboard() = default;
bool PortalClipboard::compiledIn() {
    return false;
}
ClipboardAccess PortalClipboard::access() {
    return {.read = [] { return std::optional<ClipboardSnapshot>{}; },
            .applyText = [](const QString&) { return false; },
            .applyFiles = [](const QList<QUrl>&) { return false; },
            .canApplyRemote = [] { return false; }};
}
void PortalClipboard::start() {
    emit statusChanged();
}
void PortalClipboard::stop() {
}
bool PortalClipboard::requested() const {
    return false;
}
bool PortalClipboard::approvalPending() const {
    return false;
}
QString PortalClipboard::status() const {
    return tr("Clipboard portal support was not built");
}
}
#endif
