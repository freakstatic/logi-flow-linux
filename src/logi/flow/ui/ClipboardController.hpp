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
// Apply operations must verify the clipboard contents before reporting success.
struct ClipboardAccess {
    std::function<std::optional<ClipboardSnapshot>()> read;
    std::function<bool(const QString&)> applyText;
    std::function<bool(const QList<QUrl>&)> applyFiles;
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

    Dependencies m_dependencies;
    ClipboardTransferState m_state;
    RemoteTransfer m_remote;
    bool m_daemonConnected = false;
    bool m_flowConnected = false;
    QString m_peerIdentity;
    QString m_pendingId;
    bool m_applyingRemote = false;
    bool m_uploadInFlight = false;
    bool m_uploadQueued = false;
    QList<QUrl> m_currentUrls;
    QList<QUrl> m_advertisedUrls;
    std::vector<std::unique_ptr<QTemporaryDir>> m_directories;
};

}  // namespace logi::flow::ui
