#include "logi/flow/ui/ClipboardUtils.hpp"

#include <QDateTime>
#include <QFileInfo>
#include <QDir>
#include <QSet>

#include <limits>

namespace logi::flow::ui {

QByteArray trimmedPlainTextClipboardBytes(QByteArray data) {
    while (!data.isEmpty() && data.endsWith('\0'))
        data.chop(1);
    return data;
}

QString safeReceivedFileName(QString remoteName) {
    remoteName.replace('\\', '/');
    QString name = remoteName.section('/', -1);
    for (QChar& character : name) {
        if (character.unicode() < 0x20 || character.unicode() == 0x7f)
            character = QLatin1Char('_');
    }

    // Leave space for duplicate-name suffixes while staying under NAME_MAX.
    constexpr int kMaxReceivedNameBytes = 240;
    while (!name.isEmpty() && name.toUtf8().size() > kMaxReceivedNameBytes) {
        const int last = name.size() - 1;
        if (name.at(last).isLowSurrogate() && last > 0 && name.at(last - 1).isHighSurrogate())
            name.chop(2);
        else
            name.chop(1);
    }
    if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral(".."))
        return QStringLiteral("received-file");
    return name;
}

QString clipboardFileSignature(const QList<QUrl>& urls) {
    QString signature = QStringLiteral("clipboard-file-set");
    for (const QUrl& url : urls) {
        if (!url.isLocalFile())
            continue;
        const QFileInfo fileInfo(url.toLocalFile());
        signature += QStringLiteral(" ") + QString::fromLatin1(url.toLocalFile().toUtf8().toHex()) + QLatin1Char(':') +
                     QString::number(fileInfo.size()) + QLatin1Char(':') +
                     QString::number(fileInfo.lastModified().toMSecsSinceEpoch());
    }
    return signature;
}

QByteArray gnomeCopiedFilesClipboardData(const QList<QUrl>& urls) {
    // Nautilus 42 splits every newline and treats every line after "copy" as
    // a source URI, including empty lines. Unlike text/uri-list, this target
    // must not have a trailing line terminator (or a terminating NUL).
    QByteArray data("copy");
    for (const auto& url : urls) {
        data += '\n';
        data += url.toEncoded(QUrl::FullyEncoded);
    }
    return data;
}

bool decodeHexField(const QString& field, QByteArray* decoded) {
    if (decoded == nullptr)
        return false;
    const QByteArray hex = field.toLatin1();
    if ((hex.size() & 1) != 0)
        return false;
    for (const char character : hex) {
        const bool digit = character >= '0' && character <= '9';
        const bool lowerHex = character >= 'a' && character <= 'f';
        const bool upperHex = character >= 'A' && character <= 'F';
        if (!digit && !lowerHex && !upperHex)
            return false;
    }
    const QByteArray bytes = QByteArray::fromHex(hex);
    if (bytes.toHex() != hex.toLower())
        return false;
    *decoded = bytes;
    return true;
}

bool parseBoundedInteger(const QString& value, std::uint64_t maximum, int* parsed) {
    bool ok = false;
    const qlonglong number = value.toLongLong(&ok);
    if (!ok || number < 0 || static_cast<std::uint64_t>(number) > maximum ||
        number > std::numeric_limits<int>::max())
        return false;
    if (parsed != nullptr)
        *parsed = static_cast<int>(number);
    return true;
}

bool clipboardFilePullNeedsRetry(const QMap<QString, QString>& statusFields) {
    return statusFields.value(QStringLiteral("type")) == QStringLiteral("file") &&
           statusFields.value(QStringLiteral("ready")) != QStringLiteral("1");
}

int maximumClipboardTextUploadBytes() {
    return (kClipboardControlCommandBytes - QByteArray("clipboard format=text/plain hex=\n").size()) / 2;
}

std::optional<QString> clipboardTextUploadCommand(const QByteArray& text) {
    // Empty text is not a supported clear command in the current daemon.
    if (text.isEmpty() || text.size() > maximumClipboardTextUploadBytes())
        return std::nullopt;
    return QStringLiteral("clipboard format=text/plain hex=%1\n").arg(QString::fromLatin1(text.toHex()));
}

bool clipboardAckSucceeded(const QString& response) {
    return response.trimmed() == QStringLiteral("ok clipboard acknowledged");
}

bool ClipboardTransferState::beginRemote(const QString& id) {
    if (id.isEmpty() || id == m_acknowledgedId || id == m_supersededId || id == m_supersededPendingId ||
        !m_remoteId.isEmpty())
        return false;
    ++m_generation;
    m_remoteId = id;
    if (id != m_appliedId) {
        m_committedSignature.clear();
        ++m_uploadToken;
        m_uploadSignature.clear();
    }
    m_ack = id == m_appliedId;
    m_pull = !m_ack;
    return true;
}

void ClipboardTransferState::remoteApplied() {
    m_appliedId = m_remoteId;
    m_pull = false;
    m_ack = !m_remoteId.isEmpty();
}

void ClipboardTransferState::remoteApplicationRejected() {
    if (m_appliedId == m_remoteId)
        m_appliedId.clear();
    m_ack = false;
}

bool ClipboardTransferState::acknowledge(const QString& response) {
    const bool success = m_ack && clipboardAckSucceeded(response);
    if (success)
        m_acknowledgedId = m_remoteId;
    resetRemote();
    return success;
}

void ClipboardTransferState::resetRemote() {
    ++m_generation;
    m_pull = m_ack = false;
    m_remoteId.clear();
}

void ClipboardTransferState::localChanged(const QString& pendingId) {
    m_supersededId = m_remoteId.isEmpty() ? pendingId : m_remoteId;
    m_supersededPendingId = pendingId;
    resetRemote();
    ++m_uploadToken;
    m_uploadSignature.clear();
}

void ClipboardTransferState::resetConnection() {
    resetRemote();
    m_appliedId.clear();
    m_acknowledgedId.clear();
    m_supersededId.clear();
    m_supersededPendingId.clear();
    ++m_uploadToken;
    m_uploadSignature.clear();
    m_committedSignature.clear();
}

quint64 ClipboardTransferState::beginUpload(const QString& signature) {
    if (signature.isEmpty() || signature == m_committedSignature || signature == m_uploadSignature)
        return 0;
    m_uploadSignature = signature;
    return ++m_uploadToken;
}

bool ClipboardTransferState::finishUpload(quint64 token, bool success) {
    if (token == 0 || token != m_uploadToken || m_uploadSignature.isEmpty())
        return false;
    if (success)
        m_committedSignature = m_uploadSignature;
    m_uploadSignature.clear();
    return success;
}

void ClipboardTransferState::rememberAppliedSignature(const QString& signature) {
    ++m_uploadToken;
    m_uploadSignature.clear();
    m_committedSignature = signature;
}

bool ClipboardTransferState::acceptsRemote(quint64 generation) const {
    return generation == m_generation && !m_remoteId.isEmpty();
}

ClipboardControlRequest::Result ClipboardControlRequest::complete(
    ClipboardTransferState& state, bool validResponse, const QString& response) {
    if (m_completed)
        return Result::AlreadyCompleted;
    m_completed = true;
    if (m_uploadToken != 0) {
        const bool success = validResponse && (response == "ok" || response.startsWith("ok "));
        return state.finishUpload(m_uploadToken, success) ? Result::UploadAccepted : Result::UploadRejected;
    }
    if (m_remote) {
        if (!state.acceptsRemote(m_generation))
            return Result::Stale;
        if (!validResponse)
            state.resetRemote();
    }
    return validResponse ? Result::Response : Result::Failure;
}

bool writeClipboardFile(const QByteArray& data, const ClipboardFileWriteOperations& operations) {
    return operations.open() && operations.write(data) == data.size() && operations.commit();
}

std::unique_ptr<QTemporaryDir> materializeClipboardFiles(
    ClipboardTransferState& state, const QVector<ReceivedClipboardFile>& files,
    const ClipboardFileOperations& operations) {
    const quint64 generation = state.generation();
    const auto fail = [&state]() -> std::unique_ptr<QTemporaryDir> {
        state.resetRemote();
        return nullptr;
    };
    if (files.isEmpty() || !state.acceptsRemote(generation))
        return fail();
    auto directory = operations.createDirectory();
    if (!directory || !directory->isValid())
        return fail();
    QSet<QString> names;
    QList<QUrl> urls;
    for (const auto& file : files) {
        if (!state.acceptsRemote(generation))
            return nullptr;
        const QString base = safeReceivedFileName(file.name);
        QString name = base;
        int duplicate = 1;
        while (names.contains(name))
            name = base + QStringLiteral("_%1").arg(duplicate++);
        names.insert(name);
        const QString path = QDir(directory->path()).filePath(name);
        if (!operations.save(path, file.data))
            return fail();
        urls.append(QUrl::fromLocalFile(path));
    }
    if (!state.acceptsRemote(generation))
        return nullptr;
    if (!operations.apply(urls))
        return fail();
    if (!state.acceptsRemote(generation))
        return nullptr;
    state.remoteApplied();
    return directory;
}

bool clipboardUrlsReferenceDirectory(const QList<QUrl>& urls, const QString& directory) {
    const QString prefix = QDir::cleanPath(directory) + QLatin1Char('/');
    for (const auto& url : urls) {
        if (url.isLocalFile() && QDir::cleanPath(url.toLocalFile()).startsWith(prefix))
            return true;
    }
    return false;
}

}  // namespace logi::flow::ui
