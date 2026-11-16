#pragma once

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QString>
#include <QUrl>
#include <QTemporaryDir>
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
    void nextPull() { m_pull = true; }
    void finishPull() { m_pull = false; }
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
        return !signature.isEmpty() && (signature == m_committedSignature || signature == m_uploadSignature);
    }
    [[nodiscard]] bool acceptsRemote(quint64 generation) const;
    [[nodiscard]] quint64 generation() const { return m_generation; }
    [[nodiscard]] bool pulling() const { return m_pull; }
    [[nodiscard]] bool acknowledging() const { return m_ack; }
    [[nodiscard]] const QString& remoteId() const { return m_remoteId; }
    [[nodiscard]] bool alreadyApplied(const QString& id) const { return !id.isEmpty() && id == m_appliedId; }

private:
    quint64 m_generation = 0;
    quint64 m_uploadToken = 0;
    bool m_pull = false;
    bool m_ack = false;
    QString m_remoteId, m_appliedId, m_acknowledgedId, m_supersededId, m_supersededPendingId;
    QString m_committedSignature, m_uploadSignature;
};

// One socket can report error, disconnected and timeout. Consume exactly one
// terminal event, and never let an obsolete request reset a newer transfer.
class ClipboardControlRequest {
public:
    enum class Result { AlreadyCompleted, Stale, Failure, Response, UploadAccepted, UploadRejected };
    ClipboardControlRequest(bool remote, quint64 generation, quint64 uploadToken = 0)
        : m_remote(remote), m_generation(generation), m_uploadToken(uploadToken) {}
    Result complete(ClipboardTransferState& state, bool validResponse, const QString& response);

private:
    bool m_completed = false;
    bool m_remote;
    quint64 m_generation;
    quint64 m_uploadToken;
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
[[nodiscard]] std::unique_ptr<QTemporaryDir> materializeClipboardFiles(
    ClipboardTransferState& state, const QVector<ReceivedClipboardFile>& files,
    const ClipboardFileOperations& operations);
[[nodiscard]] bool clipboardUrlsReferenceDirectory(const QList<QUrl>& urls, const QString& directory);

}  // namespace logi::flow::ui
