#include "logi/flow/ui/ClipboardController.hpp"

#include "logi/flow/ClipboardLimits.hpp"
#include "logi/flow/ui/StatusLine.hpp"

#include <QDir>
#include <QDebug>
#include <QFileInfo>
#include <QPointer>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QTimer>
#include <QRegularExpression>

#include <algorithm>
#include <chrono>
#include <utility>

namespace logi::flow::ui {
namespace {
void traceClipboardUi(const char* stage) {
    if (qEnvironmentVariableIntValue("LOGI_FLOW_CLIPBOARD_DIAGNOSTICS") != 1)
        return;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    qInfo().nospace() << "[monotonicMs=" << ms << "] clipboard ui stage=" << stage;
}
bool sameClipboard(const ClipboardSnapshot& a, const ClipboardSnapshot& b) {
    return a.urls == b.urls && a.text == b.text;
}
}  // namespace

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
    if (m_multiPeer && (status.peerId != m_targetPeerId || status.connection != m_targetConnection ||
                       status.peerIdentity != m_peerIdentity || m_targetPeerId.isEmpty()))
        return; // Selected-peer/status reorder must never retarget the broker.
    static const QRegularExpression token("^[A-Za-z0-9_.:-]{1,256}$");
    if (m_multiPeer && !status.pendingId.isEmpty() && !token.match(status.pendingId).hasMatch()) return;
    if (m_flowConnected != status.flowConnected || m_peerIdentity != status.peerIdentity) {
        m_state.resetConnection();
        resetRemote();
        m_pendingId.clear();
        m_waitingForDesktop = false;
        m_waitingBaseline.reset();
        m_waitingPrepared.reset();
    }
    m_daemonConnected = true;
    m_flowConnected = status.flowConnected;
    m_peerIdentity = status.peerIdentity;
    m_pendingId = status.pendingId;
    if (m_multiPeer && m_publishingHandoff) return;
    if (m_multiPeer && !m_remote.id.isEmpty() && m_remote.id != m_pendingId) {
        m_state.remoteApplicationRejected();
        resetRemote(); // Clip generation changed while metadata/chunks/desktop acceptance were in flight.
    }
    if (m_confirmingRemote && m_remote.id != m_pendingId) {
        m_state.remoteApplicationRejected();
        resetRemote();
    }
    if (m_confirmingRemote)
        return;
    if (m_flowConnected && !m_pendingId.isEmpty() && !m_state.alreadyApplied(m_pendingId)) {
        if (!desktopReady()) {
            if (!m_waitingForDesktop) {
                m_waitingBaseline = m_dependencies.clipboard.read();
                m_waitingPrepared.reset();
                traceClipboardUi("waiting-for-desktop-focus");
            }
            m_waitingForDesktop = true;
            emit statusMessage(tr("Incoming clipboard waiting — desktop clipboard access unavailable"));
            return;
        }
        if (m_waitingForDesktop) {
            const auto current = m_dependencies.clipboard.read();
            if (!current) {
                emit statusMessage(tr("Incoming clipboard pending — desktop clipboard is unavailable"));
                return;
            }
            const bool locallyChanged = !m_dependencies.clipboard.authoritativeLocalChanges &&
                (!m_waitingBaseline || !sameClipboard(*current, *m_waitingBaseline)) &&
                (!m_waitingPrepared || !sameClipboard(*current, *m_waitingPrepared));
            m_waitingForDesktop = false;
            m_waitingBaseline.reset();
            m_waitingPrepared.reset();
            if (locallyChanged) {
                // A newer local copy wins, not a delayed remote write on focus.
                localChanged();
                return;
            }
        }
    } else if (!m_flowConnected || m_pendingId.isEmpty()) {
        m_waitingForDesktop = false;
        m_waitingBaseline.reset();
        m_waitingPrepared.reset();
    }
    if (!m_flowConnected || m_pendingId.isEmpty() || !m_state.beginRemote(m_pendingId))
        return;
    m_remote.id = m_pendingId;
    traceClipboardUi(m_state.acknowledging() ? "ack-retry" : "pull-start");
    if (m_state.acknowledging())
        send(QString("clipboard ack clipboardId=%1\n").arg(m_pendingId));
    else
        send(QStringLiteral("clipboard pull\n"));
}

void ClipboardController::setMultiPeerMode(bool enabled) {
    if (enabled == m_multiPeer) return;
    clearTarget();
    m_multiPeer = enabled;
}

void ClipboardController::clearTarget() {
    ++m_targetGeneration;
    m_targetPeerId.clear();
    m_targetConnection.clear();
    m_peerIdentity.clear();
    m_flowConnected = false;
    m_uploadInFlight = m_uploadQueued = m_publishingHandoff = false;
    m_handoffComplete = {};
    connectionLost();
}

void ClipboardController::setTarget(const ClipboardPeerStatus& target) {
    if (!m_multiPeer) return;
    static const QRegularExpression token("^[A-Za-z0-9_.:-]{1,256}$");
    if (!target.flowConnected || !token.match(target.peerId).hasMatch() ||
        !token.match(target.connection).hasMatch()) { clearTarget(); return; }
    if (m_targetPeerId != target.peerId || m_targetConnection != target.connection ||
        m_peerIdentity != target.peerIdentity) {
        clearTarget();
        m_targetPeerId = target.peerId;
        m_targetConnection = target.connection;
        m_peerIdentity = target.peerIdentity;
    }
    observeStatus(target);
}

void ClipboardController::publishForHandoff(const ClipboardPeerStatus& target, std::function<void()> complete) {
    if (!m_multiPeer) { if (complete) complete(); return; }
    // Do not pull an old remote offer while preparing our authoritative local
    // read. The remote selection signature survives target/session changes.
    auto localTarget = target;
    localTarget.pendingId.clear();
    clearTarget(); // Advertise once for EACH accepted handoff, even to the same host.
    setTarget(localTarget);
    if (m_targetPeerId.isEmpty()) { if (complete) complete(); return; }
    m_publishingHandoff = true;
    m_handoffComplete = std::move(complete);
    localChanged();
    // A missing/unsupported/currently remote selection must not advertise a
    // stale fallback. Switching may proceed without clipboard data.
    if (!m_uploadInFlight) {
        m_publishingHandoff = false;
        auto done = std::exchange(m_handoffComplete, {});
        if (done) done();
    }
}

void ClipboardController::connectionLost() {
    ++m_targetGeneration;
    m_daemonConnected = false;
    m_state.resetConnection();
    resetRemote();
    m_pendingId.clear();
    m_waitingForDesktop = false;
    m_waitingBaseline.reset();
    m_waitingPrepared.reset();
    m_uploadInFlight = m_uploadQueued = m_publishingHandoff = false;
    m_handoffComplete = {};
}

void ClipboardController::send(const QString& command, quint64 uploadToken, const QList<QUrl>& uploadUrls) {
    const bool remote = command.startsWith("clipboard pull") || command.startsWith("clipboard ack");
    auto request = std::make_shared<ClipboardControlRequest>(remote, m_state.generation(), uploadToken);
    if (uploadToken != 0)
        m_uploadInFlight = true;
    // A lost/failed reply may still have advertised these paths to the daemon.
    m_advertisedUrls.append(uploadUrls);
    const QPointer<ClipboardController> self(this);
    auto routed = command.trimmed();
    const auto targetGeneration = m_targetGeneration;
    if (m_multiPeer) {
        if (m_targetPeerId.isEmpty() || m_targetConnection.isEmpty()) return;
        routed += QString(" peer-id=%1 connection=%2").arg(m_targetPeerId, m_targetConnection);
        if (remote && !routed.contains("clipboardId="))
            routed += QString(" clipboardId=%1").arg(m_remote.id);
    }
    routed += '\n';
    if (routed.toUtf8().size() > kClipboardControlCommandBytes) {
        completeRequest(command, {}, false, *request, uploadToken, uploadUrls);
        return;
    }
    m_dependencies.send(routed, [self, request, command, uploadToken, uploadUrls, targetGeneration]
                        (bool valid, const QString& response) {
        if (self && self->m_targetGeneration == targetGeneration)
            self->completeRequest(command, response, valid, *request, uploadToken, uploadUrls);
    });
}

void ClipboardController::completeRequest(const QString& command, const QString& response, bool valid,
                                           ClipboardControlRequest& request, quint64 uploadToken,
                                           const QList<QUrl>& uploadUrls) {
    using Result = ClipboardControlRequest::Result;
    if (m_multiPeer) {
        const auto fields = parseStatusLine(response);
        const auto peer = fields.value("peer-id", fields.value("peerId"));
        if ((!peer.isEmpty() && peer != m_targetPeerId) ||
            (fields.contains("connection") && fields.value("connection") != m_targetConnection))
            valid = false;
    }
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
            const auto generation = m_targetGeneration;
            QTimer::singleShot(0, this, [this, generation] {
                if (generation != m_targetGeneration) return;
                localChanged();
                if (m_publishingHandoff && !m_uploadInFlight) {
                    m_publishingHandoff = false;
                    auto done = std::exchange(m_handoffComplete, {});
                    if (done) done();
                }
            });
        } else if (m_publishingHandoff) {
            m_publishingHandoff = false;
            auto done = std::exchange(m_handoffComplete, {});
            if (done) done();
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
    m_confirmingRemote = false;
    m_changedDuringConfirmation = false;
}

bool ClipboardController::desktopReady() const {
    return !m_dependencies.clipboard.canApplyRemote || m_dependencies.clipboard.canApplyRemote();
}

void ClipboardController::confirmRemoteApplication(std::optional<ClipboardSnapshot> before, std::function<void()> commit) {
    m_confirmingRemote = true;
    m_changedDuringConfirmation = false;
    const auto generation = m_state.generation();
    const QPointer<ClipboardController> self(this);
    const auto completed = std::make_shared<bool>(false);
    const auto prepared = m_dependencies.clipboard.read();
    auto finish = [self, generation, completed, before = std::move(before), prepared,
                   commit = std::move(commit)](bool accepted) {
        if (std::exchange(*completed, true) || !self || !self->m_state.acceptsRemote(generation))
            return;
        self->m_confirmingRemote = false;
        const bool changed = std::exchange(self->m_changedDuringConfirmation, false);
        if (!accepted) {
            traceClipboardUi("desktop-rejected-update-retained");
            self->m_state.remoteApplicationRejected();
            self->resetRemote();
            self->m_waitingForDesktop = true;
            self->m_waitingBaseline = before;
            self->m_waitingPrepared = prepared;
            // Do not mistake asynchronous selection rejection/focus notifications
            // for a new local copy and upload the stale clipboard to Windows.
            emit self->statusMessage(tr("Desktop clipboard not accepted — incoming update remains pending"));
            if (changed && self->desktopReady()) {
                const auto current = self->m_dependencies.clipboard.read();
                if (current && (!before || !sameClipboard(*current, *before)) &&
                    (!prepared || !sameClipboard(*current, *prepared))) {
                    self->m_waitingForDesktop = false;
                    self->m_waitingBaseline.reset();
                    self->m_waitingPrepared.reset();
                    self->localChanged();
                }
            }
            return;
        }
        traceClipboardUi("desktop-confirmed");
        self->m_ignoredFileSelection.clear();
        commit();
        if (changed)
            self->localChanged(); // The committed signature suppresses our own selection event.
    };
    if (m_dependencies.clipboard.confirmApplication)
        m_dependencies.clipboard.confirmApplication(std::move(finish));
    else
        finish(true);
}

void ClipboardController::handleRemoteResponse(const QString& command, const QString& response) {
    if (command.trimmed().startsWith("clipboard ack")) {
        const auto acknowledgement = m_multiPeer && response.startsWith("ok clipboard acknowledged ")
            ? QStringLiteral("ok clipboard acknowledged") : response;
        const bool acknowledged = m_state.acknowledge(acknowledgement);
        traceClipboardUi(acknowledged ? "ack-accepted" : "ack-failed");
        if (!acknowledged)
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
    if (!desktopReady()) {
        m_waitingBaseline = m_dependencies.clipboard.read();
        m_waitingPrepared.reset();
        m_waitingForDesktop = true;
        resetRemote();
        emit statusMessage(tr("Incoming clipboard waiting — desktop clipboard access unavailable"));
        return;
    }
    const QByteArray textBytes = trimmedPlainTextClipboardBytes(m_remote.data);
    const QString text = QString::fromUtf8(textBytes);
    const auto before = m_dependencies.clipboard.read();
    bool applied = false;
    {
        const QScopedValueRollback<bool> applying(m_applyingRemote, true);
        applied = m_dependencies.clipboard.applyText(text);
    }
    if (!applied) {
        traceClipboardUi("text-apply-failed");
        resetRemote();
        return;
    }
    m_remoteSelectionSignature = QStringLiteral("text:") + QString::fromLatin1(text.toUtf8().toHex());
    confirmRemoteApplication(before, [this, text, size = textBytes.size()] {
        m_currentUrls.clear();
        m_state.rememberAppliedSignature(QStringLiteral("text:") + QString::fromLatin1(text.toUtf8().toHex()));
        m_remoteSelectionSignature = QStringLiteral("text:") + QString::fromLatin1(text.toUtf8().toHex());
        pruneDirectories();
        emit logMessage(tr("Applied remote text clipboard (%1 bytes)").arg(size));
        m_state.remoteApplied();
        traceClipboardUi("ack-send");
        send(QString("clipboard ack clipboardId=%1\n").arg(m_remote.id));
    });
}

void ClipboardController::finishFiles() {
    if (!desktopReady()) {
        m_waitingBaseline = m_dependencies.clipboard.read();
        m_waitingPrepared.reset();
        m_waitingForDesktop = true;
        resetRemote();
        emit statusMessage(tr("Incoming clipboard waiting — desktop clipboard access unavailable"));
        return;
    }
    const auto before = m_dependencies.clipboard.read();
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
        m_remoteSelectionSignature = clipboardFileSignature(urls);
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
    confirmRemoteApplication(before, [this] {
        m_state.rememberAppliedSignature(clipboardFileSignature(m_currentUrls));
        m_remoteSelectionSignature = clipboardFileSignature(m_currentUrls);
        emit statusMessage(tr("Received %1 file(s)").arg(m_currentUrls.size()));
        send(QString("clipboard ack clipboardId=%1\n").arg(m_remote.id));
    });
}

void ClipboardController::pruneDirectories() {
    std::erase_if(m_directories, [this](const auto& directory) {
        return !clipboardUrlsReferenceDirectory(m_currentUrls, directory->path()) &&
               !clipboardUrlsReferenceDirectory(m_advertisedUrls, directory->path());
    });
}

void ClipboardController::localChanged() {
    traceClipboardUi(m_applyingRemote ? "selection-change-during-apply" : "selection-change-outside-apply");
    if (m_applyingRemote)
        return;
    if (m_confirmingRemote) {
        m_changedDuringConfirmation = true;
        return;
    }
    if (m_waitingForDesktop) {
        if (!m_dependencies.clipboard.authoritativeLocalChanges)
            return; // Qt focus-refresh offers are not proof of a newer local copy.
        m_waitingForDesktop = false;
        m_waitingBaseline.reset();
        m_waitingPrepared.reset();
    }
    const auto snapshot = m_dependencies.clipboard.read();
    if (!snapshot)
        return;
    QList<QUrl> localUrls;
    QList<QUrl> supportedUrls;
    for (const auto& url : snapshot->urls) {
        if (!url.isLocalFile())
            continue;
        localUrls.append(url);
        const QFileInfo file(url.toLocalFile());
        if (file.isFile() && !file.isSymLink())
            supportedUrls.append(url);
    }
    m_currentUrls = localUrls;
    const bool ignoredFiles = !localUrls.isEmpty() && supportedUrls.isEmpty();
    if (ignoredFiles) {
        // Deduplicate ignored objects, not failed uploads. Still classify the
        // paths above on every selection event so a missing path that becomes a
        // regular file is eligible immediately. Never send their text/path fallback.
        QString selection;
        for (const auto& url : localUrls)
            selection += QString::fromLatin1(url.toEncoded().toHex()) + QLatin1Char(';');
        if (selection == m_ignoredFileSelection) {
            pruneDirectories();
            return;
        }
        m_ignoredFileSelection = std::move(selection);
    } else {
        m_ignoredFileSelection.clear();
    }
    const auto& text = snapshot->text;
    const QString signature = ignoredFiles ? QString() : !supportedUrls.isEmpty() ? clipboardFileSignature(supportedUrls)
        : QStringLiteral("text:") + QString::fromLatin1(text.toHex());
    if (m_multiPeer && signature == m_remoteSelectionSignature)
        return; // No A -> B relay when the desktop still owns A's selection.
    if (!ignoredFiles && m_state.isKnownSignature(signature))
        return;
    // Local changes win, even offline or for unsupported/empty data. No late
    // pull may overwrite the new clipboard, and no remote ACK is invented.
    m_state.localChanged(m_pendingId);
    resetRemote();
    pruneDirectories();
    if (ignoredFiles) {
        m_uploadQueued = false;
        return;
    }
    if (m_multiPeer && !m_publishingHandoff)
        return; // Local changes still supersede stale pulls, but never continuously upload/broadcast.
    if (!m_daemonConnected || !m_flowConnected)
        return;
    if (m_uploadInFlight) {
        m_uploadQueued = true;
        return;
    }
    if (!supportedUrls.isEmpty()) {
        QString command = QStringLiteral("clipboard format=file");
        for (const auto& url : supportedUrls) {
            command += QStringLiteral(" file-hex=") + QString::fromLatin1(url.toLocalFile().toUtf8().toHex());
        }
        command += '\n';
        if (command.toUtf8().size() > kClipboardControlCommandBytes) {
            emit logMessage(tr("Clipboard file paths exceed the 2-MiB single-command limit"));
            return;
        }
        const quint64 token = m_state.beginUpload(signature);
        if (token != 0)
            send(command, token, supportedUrls);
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
