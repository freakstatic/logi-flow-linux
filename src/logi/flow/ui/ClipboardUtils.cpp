#include "logi/flow/ui/ClipboardUtils.hpp"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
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
    if (!ok || number < 0 || static_cast<std::uint64_t>(number) > maximum || number > std::numeric_limits<int>::max())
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
    if (id.isEmpty() || id == _acknowledged_id || id == _superseded_id || id == _superseded_pending_id ||
        !_remote_id.isEmpty())
        return false;
    ++_generation;
    _remote_id = id;
    if (id != _applied_id) {
        _committed_signature.clear();
        ++_upload_token;
        _upload_signature.clear();
    }
    _ack = id == _applied_id;
    _pull = !_ack;
    return true;
}

void ClipboardTransferState::remoteApplied() {
    _applied_id = _remote_id;
    _pull = false;
    _ack = !_remote_id.isEmpty();
}

void ClipboardTransferState::remoteApplicationRejected() {
    if (_applied_id == _remote_id)
        _applied_id.clear();
    _ack = false;
}

bool ClipboardTransferState::acknowledge(const QString& response) {
    const bool success = _ack && clipboardAckSucceeded(response);
    if (success)
        _acknowledged_id = _remote_id;
    resetRemote();
    return success;
}

void ClipboardTransferState::resetRemote() {
    ++_generation;
    _pull = _ack = false;
    _remote_id.clear();
}

void ClipboardTransferState::localChanged(const QString& pendingId) {
    _superseded_id = _remote_id.isEmpty() ? pendingId : _remote_id;
    _superseded_pending_id = pendingId;
    resetRemote();
    ++_upload_token;
    _upload_signature.clear();
}

void ClipboardTransferState::resetConnection() {
    resetRemote();
    _applied_id.clear();
    _acknowledged_id.clear();
    _superseded_id.clear();
    _superseded_pending_id.clear();
    ++_upload_token;
    _upload_signature.clear();
    _committed_signature.clear();
}

quint64 ClipboardTransferState::beginUpload(const QString& signature) {
    if (signature.isEmpty() || signature == _committed_signature || signature == _upload_signature)
        return 0;
    _upload_signature = signature;
    return ++_upload_token;
}

bool ClipboardTransferState::finishUpload(quint64 token, bool success) {
    if (token == 0 || token != _upload_token || _upload_signature.isEmpty())
        return false;
    if (success)
        _committed_signature = _upload_signature;
    _upload_signature.clear();
    return success;
}

void ClipboardTransferState::rememberAppliedSignature(const QString& signature) {
    ++_upload_token;
    _upload_signature.clear();
    _committed_signature = signature;
}

bool ClipboardTransferState::acceptsRemote(quint64 generation) const {
    return generation == _generation && !_remote_id.isEmpty();
}

ClipboardControlRequest::Result ClipboardControlRequest::complete(ClipboardTransferState& state, bool validResponse,
                                                                  const QString& response) {
    if (_completed)
        return Result::AlreadyCompleted;
    _completed = true;
    if (_upload_token != 0) {
        const bool success = validResponse && (response == "ok" || response.startsWith("ok "));
        return state.finishUpload(_upload_token, success) ? Result::UploadAccepted : Result::UploadRejected;
    }
    if (_remote) {
        if (!state.acceptsRemote(_generation))
            return Result::Stale;
        if (!validResponse)
            state.resetRemote();
    }
    return validResponse ? Result::Response : Result::Failure;
}

bool writeClipboardFile(const QByteArray& data, const ClipboardFileWriteOperations& operations) {
    return operations.open() && operations.write(data) == data.size() && operations.commit();
}

std::unique_ptr<QTemporaryDir> materializeClipboardFiles(ClipboardTransferState& state,
                                                         const QVector<ReceivedClipboardFile>& files,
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
