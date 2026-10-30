#include "logi/flow/ui/ClipboardController.hpp"

#include "logi/flow/ClipboardLimits.hpp"
#include "logi/flow/ui/StatusLine.hpp"

#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QTimer>

#include <algorithm>
#include <utility>

namespace logi::flow::ui {

ClipboardStorage defaultClipboardStorage() {
    return {
        .createDirectory = [] {
            return std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/logi-flow-XXXXXX"));
        },
        .saveFile = [](const QString& path, const QByteArray& data) {
            QSaveFile file(path);
            return writeClipboardFile(data, {[&file] { return file.open(QIODevice::WriteOnly); },
                                              [&file](const QByteArray& bytes) { return file.write(bytes); },
                                              [&file] { return file.commit(); }});
        },
    };
}

ClipboardController::ClipboardController(Dependencies dependencies, QObject* parent)
    : QObject(parent), m_dependencies(std::move(dependencies)) {}

ClipboardController::~ClipboardController() {
    pruneDirectories();
    // Preserve sources still referenced by the desktop or a daemon advertisement.
    // Exiting the application must not turn an existing clipboard into dead URLs.
    for (auto& directory : m_directories)
        directory->setAutoRemove(false);
}

void ClipboardController::observeStatus(const ClipboardPeerStatus& status) {
    if (m_flowConnected != status.flowConnected || m_peerIdentity != status.peerIdentity) {
        m_state.resetConnection();
        resetRemote();
        m_pendingId.clear();
    }
    m_daemonConnected = true;
    m_flowConnected = status.flowConnected;
    m_peerIdentity = status.peerIdentity;
    m_pendingId = status.pendingId;
    if (!m_flowConnected || m_pendingId.isEmpty() || !m_state.beginRemote(m_pendingId))
        return;
    m_remote.id = m_pendingId;
    if (m_state.acknowledging())
        send(QString("clipboard ack clipboardId=%1\n").arg(m_pendingId));
    else
        send(QStringLiteral("clipboard pull\n"));
}

void ClipboardController::connectionLost() {
    m_daemonConnected = false;
    m_state.resetConnection();
    resetRemote();
    m_pendingId.clear();
}

void ClipboardController::send(const QString& command, quint64 uploadToken, const QList<QUrl>& uploadUrls) {
    const bool remote = command.startsWith("clipboard pull") || command.startsWith("clipboard ack");
    auto request = std::make_shared<ClipboardControlRequest>(remote, m_state.generation(), uploadToken);
    if (uploadToken != 0)
        m_uploadInFlight = true;
    // A lost/failed reply may still have advertised these paths to the daemon.
    m_advertisedUrls.append(uploadUrls);
    const QPointer<ClipboardController> self(this);
    m_dependencies.send(command, [self, request, command, uploadToken, uploadUrls](bool valid, const QString& response) {
        if (self)
            self->completeRequest(command, response, valid, *request, uploadToken, uploadUrls);
    });
}

void ClipboardController::completeRequest(const QString& command, const QString& response, bool valid,
                                           ClipboardControlRequest& request, quint64 uploadToken,
                                           const QList<QUrl>& uploadUrls) {
    using Result = ClipboardControlRequest::Result;
    const auto result = request.complete(m_state, valid, response);
    if (result == Result::AlreadyCompleted)
        return;
    if (uploadToken != 0) {
        m_uploadInFlight = false;
        const bool success = result == Result::UploadAccepted;
        if (success)
            m_advertisedUrls = uploadUrls;
        emit logMessage(success ? tr("Clipboard upload accepted") : tr("Clipboard upload failed; retry is allowed"));
        pruneDirectories();
        if (m_uploadQueued) {
            m_uploadQueued = false;
            QTimer::singleShot(0, this, &ClipboardController::localChanged);
        }
    } else if (result == Result::Response) {
        handleRemoteResponse(command, response);
    } else if (result == Result::Failure) {
        resetRemote();
    }
    // Stale failures must not reset a newer transfer. Diagnostics stay content-free.
    if (!valid)
        emit logMessage(tr("Clipboard control request failed"));
}

void ClipboardController::resetRemote() {
    m_state.resetRemote();
    m_remote = {};
}

void ClipboardController::handleRemoteResponse(const QString& command, const QString& response) {
    if (command.trimmed().startsWith("clipboard ack")) {
        if (!m_state.acknowledge(response))
            emit logMessage(tr("Clipboard acknowledgement failed"));
        resetRemote();
        return;
    }
    m_state.finishPull();
    if (!response.startsWith("ok ")) {
        emit logMessage(tr("Clipboard transfer failed"));
        resetRemote();
        return;
    }
    const auto fields = parseStatusLine(response);
    if (fields.value("clipboardId") != m_remote.id) {
        emit logMessage(QStringLiteral("Clipboard response belongs to a different update; retrying"));
        resetRemote();
        return;
    }
    const QString type = fields.value("type");
    if (type == "text") {
        int totalSize = 0;
        if (!parseBoundedInteger(fields.value("totalSize"), kMaxClipboardTransferBytes, &totalSize)) {
            resetRemote();
            return;
        }
        m_remote.format = fields.value("format");
        m_remote.data.resize(totalSize);
        m_remote.textOffset = 0;
        if (totalSize == 0)
            finishText();
        else
            requestNextChunk();
        return;
    }
    if (type == "file") {
        if (clipboardFilePullNeedsRetry(fields)) {
            // File data is not complete yet; retry metadata on the next status poll.
            resetRemote();
            return;
        }
        int fileCount = 0;
        if (!parseBoundedInteger(fields.value("clipboardFileCount"), 128, &fileCount)) {
            resetRemote();
            return;
        }
        m_remote.files.clear();
        m_remote.files.reserve(fileCount);
        std::uint64_t totalBytes = 0;
        for (int i = 0; i < fileCount; ++i) {
            const QString prefix = QStringLiteral("clipboardFile%1").arg(i);
            QByteArray nameBytes;
            int fileSize = 0;
            if (!decodeHexField(fields.value(prefix + "NameHex"), &nameBytes) ||
                !parseBoundedInteger(fields.value(prefix + "Size"), kMaxClipboardTransferBytes, &fileSize) ||
                static_cast<std::uint64_t>(fileSize) > static_cast<std::uint64_t>(kMaxClipboardTransferBytes) - totalBytes) {
                resetRemote();
                return;
            }
            totalBytes += static_cast<std::uint64_t>(fileSize);
            ReceivedClipboardFile file;
            file.name = QString::fromUtf8(nameBytes);
            file.data.resize(fileSize);
            m_remote.files.append(std::move(file));
        }
        m_remote.fileIndex = 0;
        m_remote.fileOffset = 0;
        if (m_remote.files.isEmpty())
            finishFiles();
        else
            requestNextChunk();
        return;
    }
    QByteArray chunk;
    if (!decodeHexField(fields.value("hex"), &chunk) || chunk.isEmpty() ||
        static_cast<std::size_t>(chunk.size()) > kClipboardChunkBytes) {
        resetRemote();
        return;
    }
    if (type == "text-chunk") {
        int offset = 0;
        int totalSize = 0;
        if (!parseBoundedInteger(fields.value("offset"), kMaxClipboardTransferBytes, &offset) ||
            !parseBoundedInteger(fields.value("totalSize"), kMaxClipboardTransferBytes, &totalSize) ||
            totalSize != m_remote.data.size() || offset != m_remote.textOffset || chunk.size() > totalSize - offset) {
            resetRemote();
            return;
        }
        std::ranges::copy(std::as_const(chunk), m_remote.data.begin() + offset);
        m_remote.textOffset += chunk.size();
        if (m_remote.textOffset == totalSize)
            finishText();
        else
            requestNextChunk();
        return;
    }
    if (type == "file-chunk") {
        int fileIndex = 0;
        int offset = 0;
        int totalSize = 0;
        if (!parseBoundedInteger(fields.value("fileIndex"), 127, &fileIndex) ||
            !parseBoundedInteger(fields.value("offset"), kMaxClipboardTransferBytes, &offset) ||
            !parseBoundedInteger(fields.value("totalSize"), kMaxClipboardTransferBytes, &totalSize) ||
            fileIndex != m_remote.fileIndex || fileIndex >= m_remote.files.size() || offset != m_remote.fileOffset ||
            totalSize != m_remote.files[fileIndex].data.size() || chunk.size() > totalSize - offset) {
            resetRemote();
            return;
        }
        auto& file = m_remote.files[fileIndex];
        std::ranges::copy(std::as_const(chunk), file.data.begin() + offset);
        m_remote.fileOffset += chunk.size();
        if (m_remote.fileOffset == totalSize) {
            ++m_remote.fileIndex;
            m_remote.fileOffset = 0;
        }
        requestNextChunk();
        return;
    }
    resetRemote();
}

void ClipboardController::requestNextChunk() {
    if (!m_remote.format.isEmpty()) {
        const int totalSize = m_remote.data.size();
        if (m_remote.textOffset >= totalSize) {
            finishText();
            return;
        }
        const int length = std::min(static_cast<int>(kClipboardChunkBytes), totalSize - m_remote.textOffset);
        m_state.nextPull();
        send(QString("clipboard pull text-offset=%1 length=%2\n").arg(m_remote.textOffset).arg(length));
        return;
    }
    while (m_remote.fileIndex < m_remote.files.size() &&
           m_remote.fileOffset >= m_remote.files[m_remote.fileIndex].data.size()) {
        ++m_remote.fileIndex;
        m_remote.fileOffset = 0;
    }
    if (m_remote.fileIndex >= m_remote.files.size()) {
        finishFiles();
        return;
    }
    const auto& file = m_remote.files[m_remote.fileIndex];
    const int length = std::min(static_cast<int>(kClipboardChunkBytes), file.data.size() - m_remote.fileOffset);
    m_state.nextPull();
    send(QString("clipboard pull file-index=%1 offset=%2 length=%3\n")
             .arg(m_remote.fileIndex).arg(m_remote.fileOffset).arg(length));
}

void ClipboardController::finishText() {
    if (!m_remote.format.startsWith("text/plain")) {
        emit logMessage(tr("Unsupported remote clipboard format"));
        resetRemote();
        return;
    }
    const QByteArray textBytes = trimmedPlainTextClipboardBytes(m_remote.data);
    const QString text = QString::fromUtf8(textBytes);
    bool applied = false;
    {
        const QScopedValueRollback<bool> applying(m_applyingRemote, true);
        applied = m_dependencies.clipboard.applyText(text);
    }
    if (!applied) {
        resetRemote();
        return;
    }
    m_currentUrls.clear();
    m_state.rememberAppliedSignature(QStringLiteral("text:") + QString::fromLatin1(text.toUtf8().toHex()));
    pruneDirectories();
    emit logMessage(tr("Applied remote text clipboard (%1 bytes)").arg(textBytes.size()));
    m_state.remoteApplied();
    send(QString("clipboard ack clipboardId=%1\n").arg(m_remote.id));
}

void ClipboardController::finishFiles() {
    pruneDirectories();
    constexpr std::size_t kMaxRetainedClipboardSets = 8;
    if (m_directories.size() >= kMaxRetainedClipboardSets) {
        emit logMessage(tr("Received-file retention limit reached; pending clipboard retained by daemon"));
        resetRemote();
        return;
    }
    ClipboardFileOperations operations;
    operations.createDirectory = m_dependencies.files.createDirectory;
    operations.save = m_dependencies.files.saveFile;
    operations.apply = [this](const QList<QUrl>& urls) {
        bool applied = false;
        {
            const QScopedValueRollback<bool> applying(m_applyingRemote, true);
            applied = m_dependencies.clipboard.applyFiles(urls);
        }
        if (!applied)
            return false;
        m_currentUrls = urls;
        m_state.rememberAppliedSignature(clipboardFileSignature(urls));
        emit statusMessage(tr("Received %1 file(s)").arg(urls.size()));
        return true;
    };
    auto directory = materializeClipboardFiles(m_state, m_remote.files, operations);
    if (!directory) {
        emit logMessage(tr("Received files could not all be saved/applied; pending clipboard retained by daemon"));
        resetRemote();
        return;
    }
    m_directories.push_back(std::move(directory));
    pruneDirectories();
    send(QString("clipboard ack clipboardId=%1\n").arg(m_remote.id));
}

void ClipboardController::pruneDirectories() {
    std::erase_if(m_directories, [this](const auto& directory) {
        return !clipboardUrlsReferenceDirectory(m_currentUrls, directory->path()) &&
               !clipboardUrlsReferenceDirectory(m_advertisedUrls, directory->path());
    });
}

void ClipboardController::localChanged() {
    if (m_applyingRemote)
        return;
    const auto snapshot = m_dependencies.clipboard.read();
    if (!snapshot)
        return;
    QList<QUrl> localUrls;
    for (const auto& url : snapshot->urls) {
        if (url.isLocalFile())
            localUrls.append(url);
    }
    m_currentUrls = localUrls;
    const auto& text = snapshot->text;
    const QString signature = !localUrls.isEmpty() ? clipboardFileSignature(localUrls)
        : QStringLiteral("text:") + QString::fromLatin1(text.toHex());
    if (m_state.isKnownSignature(signature))
        return;
    // Local changes win, even offline or for unsupported/empty data. No late
    // pull may overwrite the new clipboard, and no remote ACK is invented.
    m_state.localChanged(m_pendingId);
    resetRemote();
    pruneDirectories();
    if (!m_daemonConnected || !m_flowConnected)
        return;
    if (m_uploadInFlight) {
        m_uploadQueued = true;
        return;
    }
    if (!localUrls.isEmpty()) {
        QString command = QStringLiteral("clipboard format=file");
        for (const auto& url : localUrls) {
            const QFileInfo file(url.toLocalFile());
            if (!file.isFile() || file.isSymLink()) {
                emit logMessage(tr("Clipboard selection contains an unsupported/non-regular file"));
                return;
            }
            command += QStringLiteral(" file-hex=") + QString::fromLatin1(url.toLocalFile().toUtf8().toHex());
        }
        command += '\n';
        if (command.toUtf8().size() > kClipboardControlCommandBytes) {
            emit logMessage(tr("Clipboard file paths exceed the 2-MiB single-command limit"));
            return;
        }
        const quint64 token = m_state.beginUpload(signature);
        if (token != 0)
            send(command, token, localUrls);
        return;
    }
    const auto command = clipboardTextUploadCommand(text);
    if (!command) {
        if (!text.isEmpty())
            emit logMessage(tr("Clipboard text exceeds the single-command UTF-8 limit (%1 bytes)")
                                .arg(maximumClipboardTextUploadBytes()));
        return;
    }
    const quint64 token = m_state.beginUpload(signature);
    if (token != 0)
        send(*command, token);
}

}  // namespace logi::flow::ui
