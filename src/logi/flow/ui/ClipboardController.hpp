#pragma once

#include "logi/flow/ui/ClipboardUtils.hpp"

#include <QObject>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace logi::flow::ui {

struct ClipboardSnapshot {
    QList<QUrl> urls;
    QByteArray text;
};

// The controller never accesses the process-global desktop clipboard directly.
// Apply operations prepare/verify a local selection. When the platform can
// reject it asynchronously, confirmApplication is required before remote ACK.
struct ClipboardAccess {
    std::function<std::optional<ClipboardSnapshot>()> read;
    std::function<bool(const QString&)> applyText;
    std::function<bool(const QList<QUrl>&)> applyFiles;
    // A native desktop may forbid background writes. No data is pulled or
    // acknowledged while this optional readiness check rejects application.
    std::function<bool()> canApplyRemote = {};
    // applyText/applyFiles prepare a local selection; this optional asynchronous
    // check must complete before the controller acknowledges it to the daemon.
    std::function<void(std::function<void(bool)>)> confirmApplication = {};
    // A portal reports actual owner changes independently of window focus.
    // Such events must not be swallowed by an incoming application's wait.
    bool authoritativeLocalChanges = false;
};

struct ClipboardStorage {
    std::function<std::unique_ptr<QTemporaryDir>()> createDirectory;
    std::function<bool(const QString&, const QByteArray&)> saveFile;
};

[[nodiscard]] ClipboardStorage defaultClipboardStorage();

struct ClipboardPeerStatus {
    bool flowConnected = false;
    // Stable host/address/session identity, supplied by the daemon status view.
    QString peerIdentity;
    QString pendingId;
    QString peerId;
    QString connection;
};

class ClipboardController : public QObject {
    Q_OBJECT

public:
    using Completion = std::function<void(bool transportSucceeded, const QString& response)>;
    // Nonblocking transport. Invoke completion on the controller's Qt thread;
    // late or duplicate completions are guarded by request lifetime/generation.
    using SendCommand = std::function<void(const QString&, Completion)>;

    struct Dependencies {
        SendCommand send;
        ClipboardAccess clipboard;
        ClipboardStorage files = defaultClipboardStorage();
    };

    explicit ClipboardController(Dependencies dependencies, QObject* parent = nullptr);
    ~ClipboardController() override;

    void observeStatus(const ClipboardPeerStatus& status);
    void connectionLost();
    void localChanged();
    // One desktop broker. In v2 mode status/selection never chooses a target,
    // and ordinary local changes never broadcast. Only an accepted edge calls
    // publishForHandoff, after pinning a peer/session.
    void setMultiPeerMode(bool enabled);
    void setTarget(const ClipboardPeerStatus& target);
    void clearTarget();
    void publishForHandoff(const ClipboardPeerStatus& target, std::function<void()> complete);

signals:
    // Metadata only: never include clipboard contents or control command bodies.
    void logMessage(const QString& message);
    void statusMessage(const QString& message);

private:
    struct RemoteTransfer {
        QString id;
        QString format;
        QByteArray data;
        int textOffset = 0;
        QVector<ReceivedClipboardFile> files;
        int fileIndex = 0;
        int fileOffset = 0;
    };

    void send(const QString& command, quint64 uploadToken = 0, const QList<QUrl>& uploadUrls = {});
    void completeRequest(const QString& command, const QString& response, bool valid,
                         ClipboardControlRequest& request, quint64 uploadToken, const QList<QUrl>& uploadUrls);
    void handleRemoteResponse(const QString& command, const QString& response);
    void requestNextChunk();
    void finishText();
    void finishFiles();
    void resetRemote();
    void pruneDirectories();
    bool desktopReady() const;
    void confirmRemoteApplication(std::optional<ClipboardSnapshot> before, std::function<void()> commit);

    Dependencies m_dependencies;
    ClipboardTransferState m_state;
    RemoteTransfer m_remote;
    bool m_daemonConnected = false;
    bool m_flowConnected = false;
    QString m_peerIdentity;
    bool m_multiPeer = false;
    QString m_targetPeerId, m_targetConnection;
    quint64 m_targetGeneration = 0;
    QString m_remoteSelectionSignature;
    bool m_publishingHandoff = false;
    std::function<void()> m_handoffComplete;
    QString m_pendingId;
    bool m_applyingRemote = false;
    bool m_uploadInFlight = false;
    bool m_uploadQueued = false;
    bool m_confirmingRemote = false;
    bool m_changedDuringConfirmation = false;
    bool m_waitingForDesktop = false;
    std::optional<ClipboardSnapshot> m_waitingBaseline;
    std::optional<ClipboardSnapshot> m_waitingPrepared;
    QString m_ignoredFileSelection;
    QList<QUrl> m_currentUrls;
    QList<QUrl> m_advertisedUrls;
    std::vector<std::unique_ptr<QTemporaryDir>> m_directories;
};

}  // namespace logi::flow::ui
