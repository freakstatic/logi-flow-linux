#pragma once

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QString>
#include <QTemporaryDir>
#include <QUrl>
#include <QVector>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace logi::flow::ui {

[[nodiscard]] QByteArray trimmedPlainTextClipboardBytes(QByteArray data);
[[nodiscard]] QString safeReceivedFileName(QString remoteName);
[[nodiscard]] QString clipboardFileSignature(const QList<QUrl>& urls);
[[nodiscard]] QByteArray gnomeCopiedFilesClipboardData(const QList<QUrl>& urls);
[[nodiscard]] bool decodeHexField(const QString& field, QByteArray* decoded);
[[nodiscard]] bool parseBoundedInteger(const QString& value, std::uint64_t maximum, int* parsed);
[[nodiscard]] bool clipboardFilePullNeedsRetry(const QMap<QString, QString>& statusFields);

// Local control accepts at most 2 MiB per complete line, including hex expansion
// and command overhead. This is deliberately not the 64-MiB receive-data limit.
inline constexpr int kClipboardControlCommandBytes = 2 * 1024 * 1024;
[[nodiscard]] int maximumClipboardTextUploadBytes();
[[nodiscard]] std::optional<QString> clipboardTextUploadCommand(const QByteArray& text);
[[nodiscard]] bool clipboardAckSucceeded(const QString& response);

// No OS clipboard access: the UI and offline tests share these lifecycle rules.
class ClipboardTransferState {
public:
    bool beginRemote(const QString& id);
    void nextPull() { _pull = true; }
    void finishPull() { _pull = false; }
    void remoteApplied();
    void remoteApplicationRejected();
    bool acknowledge(const QString& response);
    void resetRemote();
    void localChanged(const QString& pendingId);
    void resetConnection();
    quint64 beginUpload(const QString& signature);
    bool finishUpload(quint64 token, bool success);
    void rememberAppliedSignature(const QString& signature);
    [[nodiscard]] bool isKnownSignature(const QString& signature) const {
        return !signature.isEmpty() && (signature == _committed_signature || signature == _upload_signature);
    }
    [[nodiscard]] bool acceptsRemote(quint64 generation) const;
    [[nodiscard]] quint64 generation() const { return _generation; }
    [[nodiscard]] bool pulling() const { return _pull; }
    [[nodiscard]] bool acknowledging() const { return _ack; }
    [[nodiscard]] const QString& remoteId() const { return _remote_id; }
    [[nodiscard]] bool alreadyApplied(const QString& id) const { return !id.isEmpty() && id == _applied_id; }

private:
    quint64 _generation = 0;
    quint64 _upload_token = 0;
    bool _pull = false;
    bool _ack = false;
    QString _remote_id, _applied_id, _acknowledged_id, _superseded_id, _superseded_pending_id;
    QString _committed_signature, _upload_signature;
};

// One socket can report error, disconnected and timeout. Consume exactly one
// terminal event, and never let an obsolete request reset a newer transfer.
class ClipboardControlRequest {
public:
    enum class Result {
        AlreadyCompleted,
        Stale,
        Failure,
        Response,
        UploadAccepted,
        UploadRejected
    };
    ClipboardControlRequest(bool remote, quint64 generation, quint64 uploadToken = 0)
        : _remote(remote), _generation(generation), _upload_token(uploadToken) {}
    Result complete(ClipboardTransferState& state, bool validResponse, const QString& response);

private:
    bool _completed = false;
    bool _remote;
    quint64 _generation;
    quint64 _upload_token;
};

struct ReceivedClipboardFile {
    QString name;
    QByteArray data;
};

struct ClipboardFileOperations {
    std::function<std::unique_ptr<QTemporaryDir>()> createDirectory;
    std::function<bool(const QString&, const QByteArray&)> save;
    std::function<bool(const QList<QUrl>&)> apply;
};

struct ClipboardFileWriteOperations {
    std::function<bool()> open;
    std::function<qint64(const QByteArray&)> write;
    std::function<bool()> commit;
};
[[nodiscard]] bool writeClipboardFile(const QByteArray& data, const ClipboardFileWriteOperations& operations);

// On failure no acknowledgement is authorized; temporary partial files are
// removed, and the daemon's pending update is left untouched.
[[nodiscard]] std::unique_ptr<QTemporaryDir> materializeClipboardFiles(ClipboardTransferState& state,
                                                                       const QVector<ReceivedClipboardFile>& files,
                                                                       const ClipboardFileOperations& operations);
[[nodiscard]] bool clipboardUrlsReferenceDirectory(const QList<QUrl>& urls, const QString& directory);

}  // namespace logi::flow::ui
