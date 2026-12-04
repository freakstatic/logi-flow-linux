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

struct ClipboardAccess {
    std::function<std::optional<ClipboardSnapshot>()> read;
    std::function<bool(const QString&)> applyText;
    std::function<bool(const QList<QUrl>&)> applyFiles;

    std::function<bool()> canApplyRemote = {};

    std::function<void(std::function<void(bool)>)> confirmApplication = {};

    bool authoritativeLocalChanges = false;
};

struct ClipboardStorage {
    std::function<std::unique_ptr<QTemporaryDir>()> createDirectory;
    std::function<bool(const QString&, const QByteArray&)> saveFile;
};

[[nodiscard]] ClipboardStorage defaultClipboardStorage();

struct ClipboardPeerStatus {
    bool flowConnected = false;

    QString peerIdentity{};
    QString pendingId{};
    QString peerId{};
    QString connection{};
};

class ClipboardController : public QObject {
    Q_OBJECT

public:
    using Completion = std::function<void(bool transportSucceeded, const QString& response)>;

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

    void setMultiPeerMode(bool enabled);
    void setTarget(const ClipboardPeerStatus& target);
    void clearTarget();
    void publishForHandoff(const ClipboardPeerStatus& target, std::function<void()> complete);

signals:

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
    void completeRequest(const QString& command, const QString& response, bool valid, ClipboardControlRequest& request,
                         quint64 uploadToken, const QList<QUrl>& uploadUrls);
    void handleRemoteResponse(const QString& command, const QString& response);
    void requestNextChunk();
    void finishText();
    void finishFiles();
    void resetRemote();
    void pruneDirectories();
    bool desktopReady() const;
    void confirmRemoteApplication(std::optional<ClipboardSnapshot> before, std::function<void()> commit);

    Dependencies _dependencies;
    ClipboardTransferState _state;
    RemoteTransfer _remote;
    bool _daemon_connected = false;
    bool _flow_connected = false;
    QString _peer_identity;
    bool _multi_peer = false;
    QString _target_peer_id, _target_connection;
    quint64 _target_generation = 0;
    QString _remote_selection_signature;
    bool _publishing_handoff = false;
    std::function<void()> _handoff_complete;
    QString _pending_id;
    bool _applying_remote = false;
    bool _upload_in_flight = false;
    bool _upload_queued = false;
    bool _confirming_remote = false;
    bool _changed_during_confirmation = false;
    bool _waiting_for_desktop = false;
    std::optional<ClipboardSnapshot> _waiting_baseline;
    std::optional<ClipboardSnapshot> _waiting_prepared;
    QString _ignored_file_selection;
    QList<QUrl> _current_urls;
    QList<QUrl> _advertised_urls;
    std::vector<std::unique_ptr<QTemporaryDir>> _directories;
};

}
