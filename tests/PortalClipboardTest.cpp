#include "logi/flow/ui/PortalClipboard.hpp"

#include <QCoreApplication>
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusUnixFileDescriptor>
#include <QDBusVirtualObject>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QSocketNotifier>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <iostream>
#include <stdexcept>

namespace {
namespace ui = logi::flow::ui;
const QString service = "org.freedesktop.portal.Desktop";
const QString path = "/org/freedesktop/portal/desktop";
const QString clip = "org.freedesktop.portal.Clipboard";
void require(bool ok, const char* reason) {
    if (!ok)
        throw std::runtime_error(reason);
}
void waitFor(std::function<bool()> condition, int limit = 2000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < limit) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    require(condition(), "asynchronous portal test timed out");
}
void drain(int ms = 25) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
}

class FakePortal final : public QDBusVirtualObject {
public:
    QDBusConnection bus = QDBusConnection::sessionBus();
    QString session;
    uint denied = 0, grantedDevices = 0;
    bool clipboardGranted = true, streamsGranted = false;
    bool failSet = false, failRead = false, brokenPaste = false, stallRead = false;
    bool omitReadDescriptor = false, omitWriteDescriptor = false;
    bool delayOwner = false;
    QString failMethod;
    QStringList setupCalls;
    QString receivedRestoreToken;
    QVariant restoreTokenResponse;
    int starts = 0, selectionSets = 0, selectionReads = 0, selectionWrites = 0;
    int closes = 0, doneSuccess = 0, doneFailure = 0;
    bool capabilityViolation = false;
    QByteArray external = "synthetic local clipboard";
    QByteArray pasted;
    QStringList externalTypes{"text/plain;charset=utf-8"};
    std::vector<int> heldWriters;

    FakePortal() {
        require(bus.registerService(service), "private portal name registration failed");
        require(bus.registerVirtualObject("/", this, QDBusConnection::SubPath),
                "private portal object registration failed");
    }
    ~FakePortal() override {
        for (int fd : heldWriters)
            ::close(fd);
        bus.unregisterObject("/", QDBusConnection::UnregisterTree);
        bus.unregisterService(service);
    }
    QString introspect(const QString&) const override { return QString(); }
    void owner(bool ours, QStringList types = {"text/plain;charset=utf-8"}) {
        auto message = QDBusMessage::createSignal(path, clip, "SelectionOwnerChanged");
        message.setArguments({QVariant::fromValue(QDBusObjectPath(session)),
                              QVariantMap{{"session_is_owner", ours}, {"mime_types", types}}});
        bus.send(message);
    }
    void transfer(QString type, uint serial = 1) {
        auto message = QDBusMessage::createSignal(path, clip, "SelectionTransfer");
        message.setArguments({QVariant::fromValue(QDBusObjectPath(session)), type, serial});
        bus.send(message);
    }
    void revoke() { bus.send(QDBusMessage::createSignal(session, "org.freedesktop.portal.Session", "Closed")); }
    bool handleMessage(const QDBusMessage& message, const QDBusConnection&) override {
        const auto args = message.arguments();
        const auto method = message.member();
        if (method == "Close") {
            ++closes;
            bus.send(message.createReply());
            return true;
        }
        if (message.interface() == "org.freedesktop.portal.RemoteDesktop" || method == "RequestClipboard") {
            setupCalls.append(method);
            if (method == failMethod) {
                bus.send(message.createErrorReply("org.freedesktop.portal.Error.Failed", "synthetic setup failure"));
                return true;
            }
        }
        if (message.interface() == "org.freedesktop.portal.RemoteDesktop") {
            if (method != "CreateSession" && method != "SelectDevices" && method != "Start")
                capabilityViolation = true;
            const auto options = qdbus_cast<QVariantMap>(args.back());
            auto sender = message.service().mid(1);
            sender.replace('.', '_');
            const auto requestPath = path + "/request/" + sender + '/' + options.value("handle_token").toString();
            QVariantMap result;
            if (method == "CreateSession") {
                session = path + "/session/" + sender + '/' + options.value("session_handle_token").toString();
                result["session_handle"] = session;
            } else if (method == "SelectDevices") {
                if (!options.contains("types") || options.value("types").toUInt() != 0 ||
                    options.value("persist_mode").toUInt() != 2)
                    capabilityViolation = true;
                receivedRestoreToken = options.value("restore_token").toString();
            } else if (method == "Start") {
                ++starts;
                result = {{"clipboard_enabled", clipboardGranted}, {"devices", grantedDevices}};
                if (streamsGranted)
                    result.insert("streams", QVariantList{});
                if (restoreTokenResponse.isValid())
                    result.insert("restore_token", restoreTokenResponse);

                owner(false, externalTypes);
            }
            bus.send(message.createReply({QVariant::fromValue(QDBusObjectPath(requestPath))}));
            QTimer::singleShot(0, this, [this, requestPath, result, method] {
                auto signal = QDBusMessage::createSignal(requestPath, "org.freedesktop.portal.Request", "Response");
                signal.setArguments({method == "Start" ? denied : uint(0), result});
                bus.send(signal);
            });
        } else if (message.interface() == clip) {
            if (method == "RequestClipboard")
                bus.send(message.createReply());
            else if (method == "SetSelection") {
                ++selectionSets;
                if (failSet)
                    bus.send(message.createErrorReply("org.freedesktop.portal.Error.Failed", "synthetic rejection"));
                else {
                    if (!delayOwner)
                        owner(true);
                    bus.send(message.createReply());
                }
            } else if (method == "SelectionRead") {
                ++selectionReads;
                if (failRead)
                    bus.send(message.createErrorReply("org.freedesktop.portal.Error.Failed", "synthetic read failure"));
                else if (omitReadDescriptor)
                    bus.send(message.createReply());
                else if (stallRead) {
                    int fds[2];
                    require(pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0, "stalled read fixture failed");
                    heldWriters.push_back(fds[1]);
                    QDBusUnixFileDescriptor descriptor(fds[0]);
                    ::close(fds[0]);
                    bus.send(message.createReply({QVariant::fromValue(descriptor)}));
                } else {
                    const int fd = memfd_create("synthetic-clipboard", MFD_CLOEXEC);
                    require(fd >= 0, "read fixture FD failed");
                    require(::write(fd, external.constData(), external.size()) == external.size(),
                            "read fixture write failed");
                    require(lseek(fd, 0, SEEK_SET) == 0, "read fixture rewind failed");
                    QDBusUnixFileDescriptor descriptor(fd);
                    ::close(fd);
                    bus.send(message.createReply({QVariant::fromValue(descriptor)}));
                }
            } else if (method == "SelectionWrite") {
                ++selectionWrites;
                if (omitWriteDescriptor) {
                    bus.send(message.createReply());
                    return true;
                }
                int fds[2];
                require(pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0, "write fixture pipe failed");
                QDBusUnixFileDescriptor descriptor(fds[1]);
                ::close(fds[1]);
                if (brokenPaste)
                    ::close(fds[0]);
                else {
                    auto* notifier = new QSocketNotifier(fds[0], QSocketNotifier::Read, this);
                    connect(notifier, &QSocketNotifier::activated, this, [this, notifier, fd = fds[0]] {
                        char buffer[4096];
                        const auto size = ::read(fd, buffer, sizeof(buffer));
                        if (size > 0)
                            pasted.append(buffer, size);
                        else if (size == 0) {
                            notifier->setEnabled(false);
                            ::close(fd);
                            notifier->deleteLater();
                        }
                    });
                }
                bus.send(message.createReply({QVariant::fromValue(descriptor)}));
            } else if (method == "SelectionWriteDone") {
                if (args[2].toBool())
                    ++doneSuccess;
                else
                    ++doneFailure;
                bus.send(message.createReply());
            } else
                capabilityViolation = true;
        } else
            capabilityViolation = true;
        return true;
    }
};

void lifecycleAndTransfers() {
    FakePortal fake;
    ui::PortalClipboard portal;
    auto access = portal.access();
    require(!access.canApplyRemote() && !access.read() && !portal.approvalPending(),
            "portal active before explicit consent");
    int localChanges = 0;
    QObject::connect(&portal, &ui::PortalClipboard::localChanged, &portal, [&] { ++localChanges; });
    portal.start();
    require(portal.approvalPending(), "startup could not detect an in-flight clipboard approval");
    waitFor([&] { return access.canApplyRemote(); });
    require(!portal.approvalPending(), "completed approval continued blocking the next permission");
    require(!fake.capabilityViolation && fake.starts == 1 && localChanges == 1 && access.read()->text == fake.external,
            "clipboard-only startup or initial background read failed");
    require(fake.setupCalls == QStringList{"CreateSession", "SelectDevices", "RequestClipboard", "Start"},
            "clipboard consent stages changed order");
    require(access.applyText("synthetic incoming text"), "remote text preparation failed");
    bool confirmed = false;
    access.confirmApplication([&](bool ok) { confirmed = ok; });
    waitFor([&] { return confirmed; });
    require(localChanges == 1, "own clipboard selection echoed as a local copy");
    fake.transfer("text/plain", 1);
    waitFor([&] { return fake.doneSuccess == 1; });
    require(fake.pasted == "synthetic incoming text", "FD paste did not deliver advertised contents");
    require(access.applyText(QString(100000, 'x')), "large incoming text preparation failed");
    confirmed = false;
    access.confirmApplication([&](bool ok) { confirmed = ok; });
    waitFor([&] { return confirmed; });
    fake.pasted.clear();
    fake.transfer("text/plain", 4);
    waitFor([&] { return fake.doneSuccess == 2; });
    require(fake.pasted == QByteArray(100000, 'x'), "nonblocking partial writes lost clipboard bytes");
    fake.transfer("unsupported/type", 2);
    waitFor([&] { return fake.doneFailure == 1; });
    require(fake.selectionWrites == 2, "unsupported paste allocated a data FD");

    fake.brokenPaste = true;
    fake.transfer("text/plain", 3);
    waitFor([&] { return fake.doneFailure == 2; });
    fake.brokenPaste = false;
    fake.external = "file:///fixture/one.txt\r\nfile:///fixture/directory\r\n";
    fake.owner(false, {"text/uri-list", "text/plain"});
    waitFor([&] { return localChanges == 2; });
    require(access.read()->urls.size() == 2 && access.read()->text.isEmpty(),
            "file selection was lost or converted into path text");

    fake.delayOwner = true;
    require(access.applyText("stale candidate"), "second apply failed");
    bool rejected = false;
    access.confirmApplication([&](bool ok) { rejected = !ok; });
    drain();
    fake.external = "newer local copy";
    fake.owner(false);
    waitFor([&] { return rejected && localChanges == 3; });
    require(access.read()->text == fake.external, "external owner did not replace unconfirmed incoming candidate");
    fake.revoke();
    waitFor([&] { return !portal.requested(); });
    require(!access.read() && !access.canApplyRemote(), "revocation left stale access ready");
    drain();
    require(fake.starts == 1, "permission loss automatically repeated the consent prompt");
    require(!fake.capabilityViolation, "unexpected input or screen API call");
}

void deniedAndExcessPermissions() {
    for (int mode = 0; mode < 4; ++mode) {
        FakePortal fake;
        fake.denied = mode == 0 ? 1 : 0;
        fake.grantedDevices = mode == 1 ? 2 : 0;
        fake.clipboardGranted = mode != 2;
        fake.streamsGranted = mode == 3;
        ui::PortalClipboard portal;
        portal.start();
        waitFor([&] { return !portal.requested(); });
        require(!portal.approvalPending(), "denied approval still blocked the next permission");
        drain();
        require(fake.starts == 1 && !portal.access().canApplyRemote() && fake.selectionReads == 0,
                "denied/excessive permissions did not fail closed");
    }
}

void setupStageFailures() {
    const QStringList stages{"CreateSession", "SelectDevices", "RequestClipboard", "Start"};
    for (int stage = 0; stage < stages.size(); ++stage) {
        FakePortal fake;
        fake.failMethod = stages[stage];
        ui::PortalClipboard portal;
        portal.start();
        waitFor([&] { return !portal.requested(); });
        drain();
        require(fake.setupCalls == stages.mid(0, stage + 1),
                "failed clipboard setup advanced to another stage or retried consent");
        require(!portal.approvalPending() && !portal.access().read() && !portal.access().canApplyRemote() &&
                    fake.selectionReads == 0,
                "failed clipboard setup retained access");
    }
}

void missingTransferDescriptors() {
    FakePortal fake;
    ui::PortalClipboard portal;
    const auto access = portal.access();
    portal.start();
    waitFor([&] { return access.canApplyRemote(); });
    fake.omitReadDescriptor = true;
    fake.owner(false);
    waitFor([&] { return portal.status().contains("read failed"); });
    require(!access.read() && !access.canApplyRemote(), "missing read FD retained a stale selection");
    fake.omitReadDescriptor = false;
    fake.owner(false);
    waitFor([&] { return access.canApplyRemote(); });
    require(access.applyText("synthetic paste"), "missing write FD fixture did not prepare");
    bool confirmed = false;
    access.confirmApplication([&](bool ok) { confirmed = ok; });
    waitFor([&] { return confirmed; });
    fake.omitWriteDescriptor = true;
    fake.transfer("text/plain");
    waitFor([&] { return fake.doneFailure == 1; });
    require(fake.doneSuccess == 0 && fake.pasted.isEmpty(), "missing write FD reported a successful transfer");
}

void failuresAndDestruction() {
    FakePortal fake;
    auto portal = std::make_unique<ui::PortalClipboard>();
    const auto access = portal->access();
    portal->start();
    waitFor([&] { return access.canApplyRemote(); });
    fake.failSet = true;
    require(access.applyText("rejected"), "rejection fixture did not prepare");
    bool rejected = false;
    access.confirmApplication([&](bool ok) { rejected = !ok; });
    waitFor([&] { return rejected && !portal->requested(); });
    portal->start();
    waitFor([&] { return access.canApplyRemote(); });
    fake.failRead = true;
    fake.owner(false);
    waitFor([&] { return !access.read(); });
    drain();
    require(!access.canApplyRemote(), "failed read authorized a stale remote overwrite");
    fake.failRead = false;
    fake.owner(false, {"image/png"});
    waitFor([&] { return access.read().has_value(); });
    require(access.read()->text.isEmpty() && access.read()->urls.isEmpty(),
            "unsupported format was fabricated into clipboard text");
    fake.external = QByteArray(2 * 1024 * 1024 + 1, 'x');
    const auto reads = fake.selectionReads;
    fake.owner(false);
    waitFor([&] { return fake.selectionReads > reads; });
    drain(50);
    require(!access.read() && !access.canApplyRemote(), "oversized selection bypassed bounded reading");
    portal.reset();
    require(!access.canApplyRemote() && !access.read() && !access.applyText("late"),
            "adapter callbacks outlived a destroyed portal");
}

void stoppedApprovalAndServiceLoss() {
    FakePortal fake;
    ui::PortalClipboard portal;
    const auto access = portal.access();
    portal.start();
    portal.stop();
    drain();
    require(!portal.requested() && fake.starts == 0, "canceled request created an active session");
    portal.start();
    waitFor([&] { return access.canApplyRemote(); });
    fake.bus.unregisterService(service);
    waitFor([&] { return !portal.requested(); });
    require(!access.read(), "portal service loss retained stale clipboard data");
    drain();
    require(fake.starts == 1, "service loss re-requested permission automatically");
}

void boundedTimeouts() {
    FakePortal fake;
    ui::PortalClipboard portal;
    const auto access = portal.access();
    fake.stallRead = true;
    portal.start();
    waitFor([&] { return fake.selectionReads == 1; });
    waitFor([&] { return portal.status().contains("read failed"); }, 6500);
    require(!access.read() && !access.canApplyRemote(), "stalled FD became a valid desktop baseline");
    fake.stallRead = false;
    fake.owner(false);
    waitFor([&] { return access.canApplyRemote(); });
    fake.delayOwner = true;
    require(access.applyText("unconfirmed"), "ownership timeout fixture failed");
    bool rejected = false;
    access.confirmApplication([&](bool accepted) { rejected = !accepted; });
    waitFor([&] { return rejected && !portal.requested(); }, 4500);
    drain();
    require(fake.starts == 1 && !access.read(), "ownership timeout acknowledged or auto-reprompted");
}

void controllerIntegrationWithoutDesktopOrFlow() {
    FakePortal fake;
    ui::PortalClipboard portal;
    int uploads = 0, acknowledgments = 0;
    ui::ClipboardController controller({
        .send =
            [&](const QString& command, ui::ClipboardController::Completion complete) {
                if (command.startsWith("clipboard format=")) {
                    ++uploads;
                    complete(true, "ok advertised");
                } else if (command == "clipboard pull\n") {
                    complete(true, "ok clipboardId=remote type=text format=text/plain totalSize=6");
                } else if (command.startsWith("clipboard pull text-offset=")) {
                    complete(true, "ok clipboardId=remote type=text-chunk offset=0 totalSize=6 hex=72656d6f7465");
                } else if (command == "clipboard ack clipboardId=remote\n") {
                    require(fake.selectionSets == 1, "controller acknowledged before desktop selection submission");
                    ++acknowledgments;
                    complete(true, "ok clipboard acknowledged");
                } else
                    require(false, "unexpected synthetic control request");
            },
        .clipboard = portal.access(),
    });
    QObject::connect(&portal, &ui::PortalClipboard::localChanged, &controller, &ui::ClipboardController::localChanged);
    controller.observeStatus(
        {.flowConnected = true, .peerIdentity = "private-peer", .pendingId = {}, .peerId = {}, .connection = {}});
    portal.start();
    waitFor([&] { return uploads == 1; });
    controller.observeStatus(
        {.flowConnected = true, .peerIdentity = "private-peer", .pendingId = "remote", .peerId = {}, .connection = {}});
    waitFor([&] { return acknowledgments == 1; });
    require(uploads == 1 && portal.access().read()->text == "remote", "incoming clipboard echoed as an outgoing copy");
    fake.external = "new local selection without UI focus";
    fake.owner(false);
    waitFor([&] { return uploads == 2; });
    require(acknowledgments == 1 && !fake.capabilityViolation,
            "bidirectional controller/portal integration violated ownership or capability boundaries");
}

void restoreTokenPersistenceAndValidation() {
    FakePortal fake;
    fake.restoreTokenResponse = QStringLiteral("clipboard-token-1");
    {
        ui::PortalClipboard first;
        auto access = first.access();
        first.start();
        waitFor([&] { return access.canApplyRemote(); });
        require(
            !fake.capabilityViolation && fake.receivedRestoreToken.isEmpty() && first.status().contains("remembered"),
            "first clipboard session did not request persist_mode=2 or save restore_token");
        first.stop();
        waitFor([&] { return fake.closes == 1; });
    }
    fake.restoreTokenResponse = QStringLiteral("clipboard-token-2");
    {
        ui::PortalClipboard second;
        auto access = second.access();
        second.start();
        waitFor([&] { return access.canApplyRemote(); });
        require(!fake.capabilityViolation && fake.receivedRestoreToken == "clipboard-token-1",
                "second clipboard session did not pass saved restore_token");
        second.stop();
        waitFor([&] { return fake.closes == 2; });
    }
    fake.restoreTokenResponse = QVariant(uint(99));
    {
        ui::PortalClipboard invalid;
        auto access = invalid.access();
        invalid.start();
        waitFor([&] { return !invalid.requested(); });
        require(!access.canApplyRemote() && fake.receivedRestoreToken == "clipboard-token-2",
                "invalid restore_token response was not rejected fail-closed");
    }
}
}

int main(int argc, char** argv) {
    QTemporaryDir config;
    if (!config.isValid())
        return 1;
    qputenv("XDG_CONFIG_HOME", config.path().toUtf8());
    QCoreApplication app(argc, argv);
    try {
        lifecycleAndTransfers();
        deniedAndExcessPermissions();
        setupStageFailures();
        missingTransferDescriptors();
        failuresAndDestruction();
        stoppedApprovalAndServiceLoss();
        boundedTimeouts();
        controllerIntegrationWithoutDesktopOrFlow();
        restoreTokenPersistenceAndValidation();
    } catch (const std::exception& error) {
        std::cerr << "Private clipboard portal test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
