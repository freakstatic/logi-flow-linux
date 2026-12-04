#include "logi/flow/ui/ClipboardController.hpp"

#include "logi/flow/ClipboardLimits.hpp"
#include "logi/flow/ui/StatusLine.hpp"

#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopedValueRollback>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <utility>

namespace logi::flow::ui {
namespace {
void traceClipboardUi(const char* stage) {
    if (qEnvironmentVariableIntValue("LOGI_FLOW_CLIPBOARD_DIAGNOSTICS") != 1)
        return;
    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    qInfo().nospace() << "[monotonicMs=" << ms << "] clipboard ui stage=" << stage;
}
bool sameClipboard(const ClipboardSnapshot& a, const ClipboardSnapshot& b) {
    return a.urls == b.urls && a.text == b.text;
}
}  // namespace

ClipboardStorage defaultClipboardStorage() {
    return {
        .createDirectory =
            [] { return std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/logi-flow-XXXXXX")); },
        .saveFile =
            [](const QString& path, const QByteArray& data) {
                QSaveFile file(path);
                return writeClipboardFile(data, {[&file] { return file.open(QIODevice::WriteOnly); },
                                                 [&file](const QByteArray& bytes) { return file.write(bytes); },
                                                 [&file] { return file.commit(); }});
            },
    };
}

ClipboardController::ClipboardController(Dependencies dependencies, QObject* parent)
    : QObject(parent), _dependencies(std::move(dependencies)) {
}

ClipboardController::~ClipboardController() {
    pruneDirectories();
    // Preserve sources still referenced by the desktop or a daemon advertisement.
    // Exiting the application must not turn an existing clipboard into dead URLs.
    for (auto& directory : _directories)
        directory->setAutoRemove(false);
}

void ClipboardController::observeStatus(const ClipboardPeerStatus& status) {
    if (_multi_peer && (status.peerId != _target_peer_id || status.connection != _target_connection ||
                        status.peerIdentity != _peer_identity || _target_peer_id.isEmpty()))
        return;  // Selected-peer/status reorder must never retarget the broker.
    static const QRegularExpression token("^[A-Za-z0-9_.:-]{1,256}$");
    if (_multi_peer && !status.pendingId.isEmpty() && !token.match(status.pendingId).hasMatch())
        return;
    if (_flow_connected != status.flowConnected || _peer_identity != status.peerIdentity) {
        _state.resetConnection();
        resetRemote();
        _pending_id.clear();
        _waiting_for_desktop = false;
        _waiting_baseline.reset();
        _waiting_prepared.reset();
    }
    _daemon_connected = true;
    _flow_connected = status.flowConnected;
    _peer_identity = status.peerIdentity;
    _pending_id = status.pendingId;
    if (_multi_peer && _publishing_handoff)
        return;
    if (_multi_peer && !_remote.id.isEmpty() && _remote.id != _pending_id) {
        _state.remoteApplicationRejected();
        resetRemote();  // Clip generation changed while metadata/chunks/desktop acceptance were in flight.
    }
    if (_confirming_remote && _remote.id != _pending_id) {
        _state.remoteApplicationRejected();
        resetRemote();
    }
    if (_confirming_remote)
        return;
    if (_flow_connected && !_pending_id.isEmpty() && !_state.alreadyApplied(_pending_id)) {
        if (!desktopReady()) {
            if (!_waiting_for_desktop) {
                _waiting_baseline = _dependencies.clipboard.read();
                _waiting_prepared.reset();
                traceClipboardUi("waiting-for-desktop-focus");
            }
            _waiting_for_desktop = true;
            emit statusMessage(tr("Incoming clipboard waiting — desktop clipboard access unavailable"));
            return;
        }
        if (_waiting_for_desktop) {
            const auto current = _dependencies.clipboard.read();
            if (!current) {
                emit statusMessage(tr("Incoming clipboard pending — desktop clipboard is unavailable"));
                return;
            }
            const bool locallyChanged = !_dependencies.clipboard.authoritativeLocalChanges &&
                                        (!_waiting_baseline || !sameClipboard(*current, *_waiting_baseline)) &&
                                        (!_waiting_prepared || !sameClipboard(*current, *_waiting_prepared));
            _waiting_for_desktop = false;
            _waiting_baseline.reset();
            _waiting_prepared.reset();
            if (locallyChanged) {
                // A newer local copy wins, not a delayed remote write on focus.
                localChanged();
                return;
            }
        }
    } else if (!_flow_connected || _pending_id.isEmpty()) {
        _waiting_for_desktop = false;
        _waiting_baseline.reset();
        _waiting_prepared.reset();
    }
    if (!_flow_connected || _pending_id.isEmpty() || !_state.beginRemote(_pending_id))
        return;
    _remote.id = _pending_id;
    traceClipboardUi(_state.acknowledging() ? "ack-retry" : "pull-start");
    if (_state.acknowledging())
        send(QString("clipboard ack clipboardId=%1\n").arg(_pending_id));
    else
        send(QStringLiteral("clipboard pull\n"));
}

void ClipboardController::setMultiPeerMode(bool enabled) {
    if (enabled == _multi_peer)
        return;
    clearTarget();
    _multi_peer = enabled;
}

void ClipboardController::clearTarget() {
    ++_target_generation;
    _target_peer_id.clear();
    _target_connection.clear();
    _peer_identity.clear();
    _flow_connected = false;
    _upload_in_flight = _upload_queued = _publishing_handoff = false;
    _handoff_complete = {};
    connectionLost();
}

void ClipboardController::setTarget(const ClipboardPeerStatus& target) {
    if (!_multi_peer)
        return;
    static const QRegularExpression token("^[A-Za-z0-9_.:-]{1,256}$");
    if (!target.flowConnected || !token.match(target.peerId).hasMatch() || !token.match(target.connection).hasMatch()) {
        clearTarget();
        return;
    }
    if (_target_peer_id != target.peerId || _target_connection != target.connection ||
        _peer_identity != target.peerIdentity) {
        clearTarget();
        _target_peer_id = target.peerId;
        _target_connection = target.connection;
        _peer_identity = target.peerIdentity;
    }
    observeStatus(target);
}

void ClipboardController::publishForHandoff(const ClipboardPeerStatus& target, std::function<void()> complete) {
    if (!_multi_peer) {
        if (complete)
            complete();
        return;
    }
    // Do not pull an old remote offer while preparing our authoritative local
    // read. The remote selection signature survives target/session changes.
    auto localTarget = target;
    localTarget.pendingId.clear();
    clearTarget();  // Advertise once for EACH accepted handoff, even to the same host.
    setTarget(localTarget);
    if (_target_peer_id.isEmpty()) {
        if (complete)
            complete();
        return;
    }
    _publishing_handoff = true;
    _handoff_complete = std::move(complete);
    localChanged();
    // A missing/unsupported/currently remote selection must not advertise a
    // stale fallback. Switching may proceed without clipboard data.
    if (!_upload_in_flight) {
        _publishing_handoff = false;
        auto done = std::exchange(_handoff_complete, {});
        if (done)
            done();
    }
}

void ClipboardController::connectionLost() {
    ++_target_generation;
    _daemon_connected = false;
    _state.resetConnection();
    resetRemote();
    _pending_id.clear();
    _waiting_for_desktop = false;
    _waiting_baseline.reset();
    _waiting_prepared.reset();
    _upload_in_flight = _upload_queued = _publishing_handoff = false;
    _handoff_complete = {};
}

void ClipboardController::send(const QString& command, quint64 uploadToken, const QList<QUrl>& uploadUrls) {
    const bool remote = command.startsWith("clipboard pull") || command.startsWith("clipboard ack");
    auto routed = command.trimmed();
    const auto targetGeneration = _target_generation;
    if (_multi_peer) {
        if (_target_peer_id.isEmpty() || _target_connection.isEmpty())
            return;
        routed += QString(" peer-id=%1 connection=%2").arg(_target_peer_id, _target_connection);
        if (remote && !routed.contains("clipboardId="))
            routed += QString(" clipboardId=%1").arg(_remote.id);
    }
    routed += '\n';
    auto request = std::make_shared<ClipboardControlRequest>(remote, _state.generation(), uploadToken);
    if (uploadToken != 0)
        _upload_in_flight = true;
    // A lost/failed reply may still have advertised these paths to the daemon.
    _advertised_urls.append(uploadUrls);
    const QPointer<ClipboardController> self(this);
    if (routed.toUtf8().size() > kClipboardControlCommandBytes) {
        completeRequest(command, {}, false, *request, uploadToken, uploadUrls);
        return;
    }
    _dependencies.send(routed, [self, request, command, uploadToken, uploadUrls, targetGeneration](
                                   bool valid, const QString& response) {
        if (self && self->_target_generation == targetGeneration)
            self->completeRequest(command, response, valid, *request, uploadToken, uploadUrls);
    });
}

void ClipboardController::completeRequest(const QString& command, const QString& response, bool valid,
                                          ClipboardControlRequest& request, quint64 uploadToken,
                                          const QList<QUrl>& uploadUrls) {
    using Result = ClipboardControlRequest::Result;
    if (_multi_peer) {
        const auto fields = parseStatusLine(response);
        const auto peer = fields.value("peer-id", fields.value("peerId"));
        if ((!peer.isEmpty() && peer != _target_peer_id) ||
            (fields.contains("connection") && fields.value("connection") != _target_connection))
            valid = false;
    }
    const auto result = request.complete(_state, valid, response);
    if (result == Result::AlreadyCompleted)
        return;
    if (uploadToken != 0) {
        _upload_in_flight = false;
        const bool success = result == Result::UploadAccepted;
        if (success)
            _advertised_urls = uploadUrls;
        emit logMessage(success ? tr("Clipboard upload accepted") : tr("Clipboard upload failed; retry is allowed"));
        pruneDirectories();
        if (_upload_queued) {
            _upload_queued = false;
            const auto generation = _target_generation;
            QTimer::singleShot(0, this, [this, generation] {
                if (generation != _target_generation)
                    return;
                localChanged();
                if (_publishing_handoff && !_upload_in_flight) {
                    _publishing_handoff = false;
                    auto done = std::exchange(_handoff_complete, {});
                    if (done)
                        done();
                }
            });
        } else if (_publishing_handoff) {
            _publishing_handoff = false;
            auto done = std::exchange(_handoff_complete, {});
            if (done)
                done();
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
    _state.resetRemote();
    _remote = {};
    _confirming_remote = false;
    _changed_during_confirmation = false;
}

bool ClipboardController::desktopReady() const {
    return !_dependencies.clipboard.canApplyRemote || _dependencies.clipboard.canApplyRemote();
}

void ClipboardController::confirmRemoteApplication(std::optional<ClipboardSnapshot> before,
                                                   std::function<void()> commit) {
    _confirming_remote = true;
    _changed_during_confirmation = false;
    const auto generation = _state.generation();
    const QPointer<ClipboardController> self(this);
    const auto completed = std::make_shared<bool>(false);
    const auto prepared = _dependencies.clipboard.read();
    auto finish = [self, generation, completed, before = std::move(before), prepared,
                   commit = std::move(commit)](bool accepted) {
        if (std::exchange(*completed, true) || !self || !self->_state.acceptsRemote(generation))
            return;
        self->_confirming_remote = false;
        const bool changed = std::exchange(self->_changed_during_confirmation, false);
        if (!accepted) {
            traceClipboardUi("desktop-rejected-update-retained");
            self->_state.remoteApplicationRejected();
            self->resetRemote();
            self->_waiting_for_desktop = true;
            self->_waiting_baseline = before;
            self->_waiting_prepared = prepared;
            // Do not mistake asynchronous selection rejection/focus notifications
            // for a new local copy and upload the stale clipboard to Windows.
            emit self->statusMessage(tr("Desktop clipboard not accepted — incoming update remains pending"));
            if (changed && self->desktopReady()) {
                const auto current = self->_dependencies.clipboard.read();
                if (current && (!before || !sameClipboard(*current, *before)) &&
                    (!prepared || !sameClipboard(*current, *prepared))) {
                    self->_waiting_for_desktop = false;
                    self->_waiting_baseline.reset();
                    self->_waiting_prepared.reset();
                    self->localChanged();
                }
            }
            return;
        }
        traceClipboardUi("desktop-confirmed");
        self->_ignored_file_selection.clear();
        commit();
        if (changed)
            self->localChanged();  // The committed signature suppresses our own selection event.
    };
    if (_dependencies.clipboard.confirmApplication)
        _dependencies.clipboard.confirmApplication(std::move(finish));
    else
        finish(true);
}

void ClipboardController::handleRemoteResponse(const QString& command, const QString& response) {
    if (command.trimmed().startsWith("clipboard ack")) {
        const auto acknowledgement = _multi_peer && response.startsWith("ok clipboard acknowledged ")
                                         ? QStringLiteral("ok clipboard acknowledged")
                                         : response;
        const bool acknowledged = _state.acknowledge(acknowledgement);
        traceClipboardUi(acknowledged ? "ack-accepted" : "ack-failed");
        if (!acknowledged)
            emit logMessage(tr("Clipboard acknowledgement failed"));
        resetRemote();
        return;
    }
    _state.finishPull();
    if (!response.startsWith("ok ")) {
        emit logMessage(tr("Clipboard transfer failed"));
        resetRemote();
        return;
    }
    const auto fields = parseStatusLine(response);
    if (fields.value("clipboardId") != _remote.id) {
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
        _remote.format = fields.value("format");
        _remote.data.resize(totalSize);
        _remote.textOffset = 0;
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
        _remote.files.clear();
        _remote.files.reserve(fileCount);
        std::uint64_t totalBytes = 0;
        for (int i = 0; i < fileCount; ++i) {
            const QString prefix = QStringLiteral("clipboardFile%1").arg(i);
            QByteArray nameBytes;
            int fileSize = 0;
            if (!decodeHexField(fields.value(prefix + "NameHex"), &nameBytes) ||
                !parseBoundedInteger(fields.value(prefix + "Size"), kMaxClipboardTransferBytes, &fileSize) ||
                static_cast<std::uint64_t>(fileSize) >
                    static_cast<std::uint64_t>(kMaxClipboardTransferBytes) - totalBytes) {
                resetRemote();
                return;
            }
            totalBytes += static_cast<std::uint64_t>(fileSize);
            ReceivedClipboardFile file;
            file.name = QString::fromUtf8(nameBytes);
            file.data.resize(fileSize);
            _remote.files.append(std::move(file));
        }
        _remote.fileIndex = 0;
        _remote.fileOffset = 0;
        if (_remote.files.isEmpty())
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
            totalSize != _remote.data.size() || offset != _remote.textOffset || chunk.size() > totalSize - offset) {
            resetRemote();
            return;
        }
        std::ranges::copy(std::as_const(chunk), _remote.data.begin() + offset);
        _remote.textOffset += chunk.size();
        if (_remote.textOffset == totalSize)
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
            fileIndex != _remote.fileIndex || fileIndex >= _remote.files.size() || offset != _remote.fileOffset ||
            totalSize != _remote.files[fileIndex].data.size() || chunk.size() > totalSize - offset) {
            resetRemote();
            return;
        }
        auto& file = _remote.files[fileIndex];
        std::ranges::copy(std::as_const(chunk), file.data.begin() + offset);
        _remote.fileOffset += chunk.size();
        if (_remote.fileOffset == totalSize) {
            ++_remote.fileIndex;
            _remote.fileOffset = 0;
        }
        requestNextChunk();
        return;
    }
    resetRemote();
}

void ClipboardController::requestNextChunk() {
    if (!_remote.format.isEmpty()) {
        const int totalSize = _remote.data.size();
        if (_remote.textOffset >= totalSize) {
            finishText();
            return;
        }
        const int length = std::min(static_cast<int>(kClipboardChunkBytes), totalSize - _remote.textOffset);
        _state.nextPull();
        send(QString("clipboard pull text-offset=%1 length=%2\n").arg(_remote.textOffset).arg(length));
        return;
    }
    while (_remote.fileIndex < _remote.files.size() &&
           _remote.fileOffset >= _remote.files[_remote.fileIndex].data.size()) {
        ++_remote.fileIndex;
        _remote.fileOffset = 0;
    }
    if (_remote.fileIndex >= _remote.files.size()) {
        finishFiles();
        return;
    }
    const auto& file = _remote.files[_remote.fileIndex];
    const int length = std::min(static_cast<int>(kClipboardChunkBytes), file.data.size() - _remote.fileOffset);
    _state.nextPull();
    send(QString("clipboard pull file-index=%1 offset=%2 length=%3\n")
             .arg(_remote.fileIndex)
             .arg(_remote.fileOffset)
             .arg(length));
}

void ClipboardController::finishText() {
    if (!_remote.format.startsWith("text/plain")) {
        emit logMessage(tr("Unsupported remote clipboard format"));
        resetRemote();
        return;
    }
    if (!desktopReady()) {
        _waiting_baseline = _dependencies.clipboard.read();
        _waiting_prepared.reset();
        _waiting_for_desktop = true;
        resetRemote();
        emit statusMessage(tr("Incoming clipboard waiting — desktop clipboard access unavailable"));
        return;
    }
    const QByteArray textBytes = trimmedPlainTextClipboardBytes(_remote.data);
    const QString text = QString::fromUtf8(textBytes);
    const auto before = _dependencies.clipboard.read();
    bool applied = false;
    {
        const QScopedValueRollback<bool> applying(_applying_remote, true);
        applied = _dependencies.clipboard.applyText(text);
    }
    if (!applied) {
        traceClipboardUi("text-apply-failed");
        resetRemote();
        return;
    }
    const QString signature = QStringLiteral("text:") + QString::fromLatin1(textBytes.toHex());
    _remote_selection_signature = signature;
    confirmRemoteApplication(before, [this, signature, size = textBytes.size()] {
        _current_urls.clear();
        _state.rememberAppliedSignature(signature);
        _remote_selection_signature = signature;
        pruneDirectories();
        emit logMessage(tr("Applied remote text clipboard (%1 bytes)").arg(size));
        _state.remoteApplied();
        traceClipboardUi("ack-send");
        send(QString("clipboard ack clipboardId=%1\n").arg(_remote.id));
    });
}

void ClipboardController::finishFiles() {
    if (!desktopReady()) {
        _waiting_baseline = _dependencies.clipboard.read();
        _waiting_prepared.reset();
        _waiting_for_desktop = true;
        resetRemote();
        emit statusMessage(tr("Incoming clipboard waiting — desktop clipboard access unavailable"));
        return;
    }
    const auto before = _dependencies.clipboard.read();
    pruneDirectories();
    constexpr std::size_t kMaxRetainedClipboardSets = 8;
    if (_directories.size() >= kMaxRetainedClipboardSets) {
        emit logMessage(tr("Received-file retention limit reached; pending clipboard retained by daemon"));
        resetRemote();
        return;
    }
    ClipboardFileOperations operations;
    operations.createDirectory = _dependencies.files.createDirectory;
    operations.save = _dependencies.files.saveFile;
    operations.apply = [this](const QList<QUrl>& urls) {
        bool applied = false;
        {
            const QScopedValueRollback<bool> applying(_applying_remote, true);
            applied = _dependencies.clipboard.applyFiles(urls);
        }
        if (!applied)
            return false;
        _current_urls = urls;
        _remote_selection_signature = clipboardFileSignature(urls);
        return true;
    };
    auto directory = materializeClipboardFiles(_state, _remote.files, operations);
    if (!directory) {
        emit logMessage(tr("Received files could not all be saved/applied; pending clipboard retained by daemon"));
        resetRemote();
        return;
    }
    _directories.push_back(std::move(directory));
    pruneDirectories();
    confirmRemoteApplication(before, [this] {
        const QString signature = clipboardFileSignature(_current_urls);
        _state.rememberAppliedSignature(signature);
        _remote_selection_signature = signature;
        emit statusMessage(tr("Received %1 file(s)").arg(_current_urls.size()));
        send(QString("clipboard ack clipboardId=%1\n").arg(_remote.id));
    });
}

void ClipboardController::pruneDirectories() {
    std::erase_if(_directories, [this](const auto& directory) {
        return !clipboardUrlsReferenceDirectory(_current_urls, directory->path()) &&
               !clipboardUrlsReferenceDirectory(_advertised_urls, directory->path());
    });
}

void ClipboardController::localChanged() {
    traceClipboardUi(_applying_remote ? "selection-change-during-apply" : "selection-change-outside-apply");
    if (_applying_remote)
        return;
    if (_confirming_remote) {
        _changed_during_confirmation = true;
        return;
    }
    if (_waiting_for_desktop) {
        if (!_dependencies.clipboard.authoritativeLocalChanges)
            return;  // Qt focus-refresh offers are not proof of a newer local copy.
        _waiting_for_desktop = false;
        _waiting_baseline.reset();
        _waiting_prepared.reset();
    }
    const auto snapshot = _dependencies.clipboard.read();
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
    _current_urls = localUrls;
    const bool ignoredFiles = !localUrls.isEmpty() && supportedUrls.isEmpty();
    if (ignoredFiles) {
        // Deduplicate ignored objects, not failed uploads. Still classify the
        // paths above on every selection event so a missing path that becomes a
        // regular file is eligible immediately. Never send their text/path fallback.
        QString selection;
        for (const auto& url : localUrls)
            selection += QString::fromLatin1(url.toEncoded().toHex()) + QLatin1Char(';');
        if (selection == _ignored_file_selection) {
            pruneDirectories();
            return;
        }
        _ignored_file_selection = std::move(selection);
    } else {
        _ignored_file_selection.clear();
    }
    const auto& text = snapshot->text;
    const QString signature = ignoredFiles               ? QString()
                              : !supportedUrls.isEmpty() ? clipboardFileSignature(supportedUrls)
                                                         : QStringLiteral("text:") + QString::fromLatin1(text.toHex());
    if (_multi_peer && signature == _remote_selection_signature)
        return;  // No A -> B relay when the desktop still owns A's selection.
    if (!ignoredFiles && _state.isKnownSignature(signature))
        return;
    // Local changes win, even offline or for unsupported/empty data. No late
    // pull may overwrite the new clipboard, and no remote ACK is invented.
    _state.localChanged(_pending_id);
    resetRemote();
    pruneDirectories();
    if (ignoredFiles) {
        _upload_queued = false;
        return;
    }
    if (_multi_peer && !_publishing_handoff)
        return;  // Local changes still supersede stale pulls, but never continuously upload/broadcast.
    if (!_daemon_connected || !_flow_connected)
        return;
    if (_upload_in_flight) {
        _upload_queued = true;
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
        const quint64 token = _state.beginUpload(signature);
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
    const quint64 token = _state.beginUpload(signature);
    if (token != 0)
        send(*command, token);
}

}  // namespace logi::flow::ui
