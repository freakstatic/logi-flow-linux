#include "logi/flow/ClipboardLimits.hpp"
#include "logi/flow/ui/ClipboardController.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>

#include <sys/stat.h>

#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
namespace ui = logi::flow::ui;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

QString textMetadata(const QString& id, int size, const QString& format = "text/plain") {
    return QString("ok clipboard pending=1 type=text clipboardId=%1 format=%2 totalSize=%3").arg(id, format).arg(size);
}

QString textChunk(const QString& id, int offset, int total, const QByteArray& bytes) {
    return QString("ok clipboard pending=1 type=text-chunk clipboardId=%1 offset=%2 totalSize=%3 hex=%4")
        .arg(id)
        .arg(offset)
        .arg(total)
        .arg(QString::fromLatin1(bytes.toHex()));
}

struct Harness {
    struct Request {
        QString command;
        ui::ClipboardController::Completion complete;
    };

    QTemporaryDir root;
    std::vector<Request> requests;
    ui::ClipboardSnapshot local;
    bool readable = true;
    bool applySucceeds = true;
    bool desktopReady = true;
    bool asynchronousConfirmation = false;
    std::vector<std::function<void(bool)>> confirmations;
    bool directorySucceeds = true;
    int failSaveAt = -1;
    int saves = 0;
    int textApplications = 0;
    int fileApplications = 0;
    QStringList directories;
    QStringList logs;
    QStringList statuses;
    std::unique_ptr<ui::ClipboardController> controller;

    explicit Harness(bool authoritativeChanges = false) {
        require(root.isValid(), "temporary fixture directory failed");
        const auto files = ui::defaultClipboardStorage();
        controller = std::make_unique<ui::ClipboardController>(ui::ClipboardController::Dependencies{
            .send =
                [this](const QString& command, ui::ClipboardController::Completion complete) {
                    requests.push_back({command, std::move(complete)});
                },
            .clipboard = {
                .read = [this]() -> std::optional<ui::ClipboardSnapshot> {
                    return readable ? std::optional(local) : std::nullopt;
                },
                .applyText =
                    [this](const QString& text) {
                        ++textApplications;
                        if (!applySucceeds)
                            return false;
                        local = {{}, text.toUtf8()};
                        controller->localChanged();  // Synchronous desktop change notification.
                        return true;
                    },
                .applyFiles =
                    [this](const QList<QUrl>& urls) {
                        ++fileApplications;
                        if (!applySucceeds)
                            return false;
                        local = {urls, {}};
                        controller->localChanged();
                        return true;
                    },
                .canApplyRemote = [this] { return desktopReady; },
                .confirmApplication =
                    [this](std::function<void(bool)> complete) {
                        if (asynchronousConfirmation)
                            confirmations.push_back(std::move(complete));
                        else
                            complete(true);
                    },
                .authoritativeLocalChanges = authoritativeChanges,
            },
            .files = {
                .createDirectory = [this]() -> std::unique_ptr<QTemporaryDir> {
                    if (!directorySucceeds)
                        return nullptr;
                    auto result = std::make_unique<QTemporaryDir>(root.filePath("received-XXXXXX"));
                    directories.append(result->path());
                    return result;
                },
                .saveFile =
                    [this, save = files.saveFile](const QString& path, const QByteArray& bytes) {
                        ++saves;
                        return saves != failSaveAt && save(path, bytes);
                    },
            },
        });
        QObject::connect(controller.get(), &ui::ClipboardController::logMessage, controller.get(),
                         [this](const QString& message) { logs.append(message); });
        QObject::connect(controller.get(), &ui::ClipboardController::statusMessage, controller.get(),
                         [this](const QString& message) { statuses.append(message); });
    }

    void status(const QString& id = {}, const QString& peer = "peer/session-a", bool connected = true) {
        controller->observeStatus({.flowConnected = connected, .peerIdentity = peer, .pendingId = id});
    }

    void reply(std::size_t index, const QString& text, bool success = true) {
        require(index < requests.size(), "missing expected control request");
        // Completion may append a new request; don't hold a vector element reference.
        const auto complete = requests[index].complete;
        complete(success, text);
    }

    std::size_t last() const {
        require(!requests.empty(), "expected a control request");
        return requests.size() - 1;
    }
    const QString& command() const { return requests[last()].command; }

    std::size_t prepareText(const QString& id, const QByteArray& bytes) {
        status(id);
        require(command() == "clipboard pull\n", "text transfer did not request metadata");
        reply(last(), textMetadata(id, bytes.size()));
        int offset = 0;
        while (offset < bytes.size()) {
            const auto chunk = bytes.mid(offset, static_cast<int>(logi::flow::kClipboardChunkBytes));
            reply(last(), textChunk(id, offset, bytes.size(), chunk));
            offset += chunk.size();
        }
        return last();
    }

    std::size_t receiveText(const QString& id, const QByteArray& bytes) {
        prepareText(id, bytes);
        require(command() == QString("clipboard ack clipboardId=%1\n").arg(id), "text applied without ACK request");
        return last();
    }

    std::size_t receiveFiles(const QString& id, const QVector<ui::ReceivedClipboardFile>& files) {
        status(id);
        require(command() == "clipboard pull\n", "file transfer did not request metadata");
        QString metadata = QString("ok clipboard pending=1 type=file clipboardId=%1 ready=1 clipboardFileCount=%2")
                               .arg(id)
                               .arg(files.size());
        for (int index = 0; index < files.size(); ++index) {
            metadata += QString(" clipboardFile%1NameHex=%2 clipboardFile%1Size=%3")
                            .arg(index)
                            .arg(QString::fromLatin1(files[index].name.toUtf8().toHex()))
                            .arg(files[index].data.size());
        }
        reply(last(), metadata);
        for (int index = 0; index < files.size(); ++index) {
            int offset = 0;
            while (offset < files[index].data.size()) {
                const auto bytes = files[index].data.mid(offset, static_cast<int>(logi::flow::kClipboardChunkBytes));
                const auto response =
                    QString("ok clipboard type=file-chunk clipboardId=%1 fileIndex=%2 offset=%3 totalSize=%4 hex=%5")
                        .arg(id)
                        .arg(index)
                        .arg(offset)
                        .arg(files[index].data.size())
                        .arg(QString::fromLatin1(bytes.toHex()));
                reply(last(), response);
                offset += bytes.size();
            }
        }
        return last();
    }

    QUrl sourceFile(const QString& name = "source.txt") {
        QFile file(root.filePath(name));
        require(file.open(QIODevice::WriteOnly) && file.write("fixture") == 7, "source fixture failed");
        file.close();
        return QUrl::fromLocalFile(file.fileName());
    }
};

void textAssemblyAndAckRetry() {
    Harness h;
    const QByteArray bytes = QByteArray("CONTROLLER_PRIVATE_TEST ") + QByteArray::fromHex("c3a9") + QByteArray(2, '\0');
    h.status("text");
    h.status("text");
    require(h.requests.size() == 1, "status polling raced a second metadata pull");
    h.reply(0, textMetadata("text", bytes.size()));
    require(h.command() == QString("clipboard pull text-offset=0 length=%1\n").arg(bytes.size()), "text range changed");
    h.reply(1, textChunk("text", 0, bytes.size(), bytes.left(3)));
    require(h.command() == QString("clipboard pull text-offset=3 length=%1\n").arg(bytes.size() - 3),
            "short chunk lost offset");
    h.reply(2, textChunk("text", 3, bytes.size(), bytes.mid(3)));
    require(h.textApplications == 1 && h.local.text == bytes.left(bytes.size() - 2), "text/UTF-8/NUL trimming changed");
    require(h.command() == "clipboard ack clipboardId=text\n", "text was not acknowledged after application");
    const auto ack = h.last();
    h.controller->localChanged();  // Delayed change notification must not echo the remote clipboard.
    require(h.requests.size() == ack + 1, "remote text echoed as a local upload");
    h.reply(ack, {}, false);
    h.status("text");
    require(h.command() == "clipboard ack clipboardId=text\n" && h.textApplications == 1,
            "failed ACK re-applied clipboard");
    h.reply(h.last(), "ok clipboard acknowledged");
    const auto count = h.requests.size();
    h.status("text");
    require(h.requests.size() == count, "acknowledged update was pulled again");
    require(!h.logs.join('\n').contains("CONTROLLER_PRIVATE_TEST"), "diagnostics leaked clipboard data");
}

void largeTextAndApplyFailure() {
    Harness h;
    const QByteArray bytes(static_cast<int>(logi::flow::kClipboardChunkBytes) + 7, 'x');
    const auto ack = h.receiveText("large", bytes);
    require(h.local.text == bytes && h.requests.size() == 4, "large text was not assembled in bounded chunks");
    h.reply(ack, "ok clipboard acknowledged");
    h.applySucceeds = false;
    h.status("failed");
    h.reply(h.last(), textMetadata("failed", 1));
    const auto chunk = h.last();
    h.reply(chunk, textChunk("failed", 0, 1, "z"));
    require(h.last() == chunk && h.local.text == bytes, "failed desktop apply was acknowledged");
}

void nativeFocusAndConfirmation() {
    Harness h;
    h.local.text = "original local clipboard";
    h.desktopReady = false;
    h.status("remote");
    h.status("remote");
    require(h.requests.empty() && h.textApplications == 0 && !h.statuses.isEmpty(),
            "background desktop restriction pulled/applied/acknowledged instead of waiting");
    h.controller->localChanged();  // Native selection offer while focus is returning.
    h.desktopReady = true;
    h.asynchronousConfirmation = true;
    h.status("remote");
    h.reply(h.last(), textMetadata("remote", 3));
    h.reply(h.last(), textChunk("remote", 0, 3, "new"));
    require(h.confirmations.size() == 1 && h.requests.size() == 2,
            "local-cache match was acknowledged before desktop confirmation");
    h.local.text = "original local clipboard";  // Compositor rejects our local source.
    h.controller->localChanged();
    h.desktopReady = false;
    const auto rejected = h.confirmations.front();
    rejected(false);
    h.status("remote");
    require(h.requests.size() == 2 && h.local.text == "original local clipboard",
            "rejected write was acknowledged, echoed stale data or lost its deferred update");
    h.desktopReady = true;
    h.status("remote");
    require(h.command() == "clipboard pull\n", "focus return did not retry retained data");
    h.reply(h.last(), textMetadata("remote", 3));
    h.reply(h.last(), textChunk("remote", 0, 3, "new"));
    require(h.confirmations.size() == 2 && h.requests.size() == 4, "retry acknowledged before confirmation");
    const auto accepted = h.confirmations.back();
    accepted(true);
    require(h.command() == "clipboard ack clipboardId=remote\n", "confirmed write was not acknowledged");
    const auto count = h.requests.size();
    rejected(true);
    accepted(false);
    require(h.requests.size() == count, "duplicate/stale desktop callbacks repeated an acknowledgement");
    h.reply(h.last(), {}, false);
    h.desktopReady = false;
    h.status("remote");
    require(h.command() == "clipboard ack clipboardId=remote\n" && h.textApplications == 2,
            "loss of focus blocked an already-confirmed ACK retry or reapplied text");
}

void deferredLocalCopyWins() {
    for (const bool duringConfirmation : {false, true}) {
        Harness h;
        h.local.text = "before";
        h.asynchronousConfirmation = true;
        h.desktopReady = duringConfirmation;
        if (duringConfirmation)
            h.prepareText("remote", "remote text");
        else
            h.status("remote");
        h.local.text = "new user copy";
        h.controller->localChanged();
        if (duringConfirmation)
            h.confirmations.back()(false);
        else {
            h.desktopReady = true;
            h.status("remote");
        }
        require(h.command().startsWith("clipboard format=text/plain hex=") && h.local.text == "new user copy",
                "deferred remote application overwrote or hid a newer local copy");
        for (const auto& request : h.requests)
            require(!request.command.startsWith("clipboard ack"), "newer local copy falsely acknowledged remote data");
    }
    Harness unknownBaseline;
    unknownBaseline.readable = false;
    unknownBaseline.desktopReady = false;
    unknownBaseline.status("remote");
    unknownBaseline.readable = true;
    unknownBaseline.desktopReady = true;
    unknownBaseline.local.text = "new local data with no safe baseline";
    unknownBaseline.status("remote");
    require(unknownBaseline.command().startsWith("clipboard format=text/plain hex=") &&
                unknownBaseline.textApplications == 0,
            "unavailable desktop baseline allowed a deferred remote overwrite of local data");
}

void portalLocalChangesDoNotWaitForIncomingApplication() {
    Harness h(true);
    h.local.text = "before";
    h.desktopReady = false;
    h.status("incoming");
    h.local.text = "new user copy";
    h.controller->localChanged();  // A compositor owner event, not Qt focus refresh.
    require(h.requests.size() == 1 && h.command().startsWith("clipboard format=text/plain hex="),
            "incoming desktop wait blocked an authoritative outgoing local copy");
    h.reply(0, "ok advertised");
    h.desktopReady = true;
    h.status("incoming");
    require(h.requests.size() == 1 && h.textApplications == 0,
            "deferred incoming clipboard overwrote a newer portal selection");

    Harness ready(true);
    ready.readable = false;
    ready.desktopReady = false;
    ready.status("remote");
    ready.readable = ready.desktopReady = true;
    ready.local.text = "cached selection";  // No actual owner-change notification.
    ready.status("remote");
    require(ready.command() == "clipboard pull\n",
            "portal readiness was incorrectly interpreted as a newer local copy");
    ready.reply(0, textMetadata("remote", 1));
    ready.reply(1, textChunk("remote", 0, 1, "r"));
    require(ready.command() == "clipboard ack clipboardId=remote\n", "portal remote application did not complete");
}

void fileConfirmationAndStaleDesktopCallbacks() {
    Harness files;
    files.asynchronousConfirmation = true;
    files.local.text = "original";
    files.receiveFiles("files", {{"fixture.txt", "contents"}});
    require(files.confirmations.size() == 1 && !files.command().startsWith("clipboard ack"),
            "files were acknowledged before desktop confirmation");
    files.local = {{}, "original"};
    files.controller->localChanged();
    files.desktopReady = false;
    files.confirmations.back()(false);
    files.status("files");
    files.desktopReady = true;
    files.status("files");
    require(files.command() == "clipboard pull\n", "rejected files retained an applied marker and bypassed retry");

    Harness stale;
    stale.asynchronousConfirmation = true;
    stale.prepareText("old", "old");
    const auto complete = stale.confirmations.back();
    stale.status("replacement");
    const auto count = stale.requests.size();
    complete(true);
    require(stale.requests.size() == count && stale.command() == "clipboard pull\n",
            "superseded desktop confirmation acknowledged an old update");
    stale.controller.reset();
    complete(false);  // A destroyed controller is never accessed.

    Harness lostFocus;
    lostFocus.local.text = "original";
    lostFocus.status("remote");
    lostFocus.reply(lostFocus.last(), textMetadata("remote", 1));
    lostFocus.desktopReady = false;
    lostFocus.reply(lostFocus.last(), textChunk("remote", 0, 1, "x"));
    require(lostFocus.textApplications == 0 && lostFocus.local.text == "original" && lostFocus.requests.size() == 2,
            "focus lost during transfer still applied or acknowledged the clipboard");

    Harness unconfirmed;
    unconfirmed.asynchronousConfirmation = true;
    unconfirmed.local.text = "before";
    unconfirmed.prepareText("remote", "unconfirmed native cache");
    unconfirmed.desktopReady = false;
    unconfirmed.confirmations.back()(false);  // Timeout can leave Qt's candidate cached locally.
    unconfirmed.desktopReady = true;
    unconfirmed.status("remote");
    require(unconfirmed.command() == "clipboard pull\n",
            "unconfirmed local cache was echoed as a new user copy instead of retaining the remote update");
}

void invalidRemoteResponses() {
    const QStringList invalid{
        "error unavailable",
        "ok clipboardId=wrong type=text totalSize=1 format=text/plain",
        "ok clipboardId=bad type=text totalSize=67108865 format=text/plain",
        "ok clipboardId=bad type=file ready=1 clipboardFileCount=129",
        "ok clipboardId=bad type=file ready=1 clipboardFileCount=1 clipboardFile0NameHex=78 "
        "clipboardFile0Size=67108865",
        "ok clipboardId=bad type=file-chunk fileIndex=0 offset=0 totalSize=1 hex=78",
    };
    for (const auto& response : invalid) {
        Harness h;
        h.status("bad");
        h.reply(0, response);
        require(h.requests.size() == 1 && h.textApplications == 0 && h.fileApplications == 0,
                "invalid metadata was applied or acknowledged");
        h.status("bad");
        require(h.requests.size() == 2 && h.command() == "clipboard pull\n", "failed transfer cannot retry");
    }
    for (const auto& response : {
             QString("ok clipboardId=bad type=text-chunk totalSize=4 offset=1 hex=78"),
             QString("ok clipboardId=bad type=text-chunk totalSize=5 offset=0 hex=78"),
             QString("ok clipboardId=bad type=text-chunk totalSize=4 offset=0 hex=7"),
             QString("ok clipboardId=bad type=text-chunk totalSize=4 offset=0 hex=7878787878"),
         }) {
        Harness h;
        h.status("bad");
        h.reply(0, textMetadata("bad", 4));
        h.reply(1, response);
        require(h.requests.size() == 2 && h.textApplications == 0, "invalid text chunk was accepted");
    }
    Harness retry;
    retry.status("pending-files");
    retry.reply(0, "ok clipboardId=pending-files type=file ready=0");
    retry.status("pending-files");
    require(retry.requests.size() == 2 && retry.directories.isEmpty(), "incomplete files were materialized");

    const QStringList invalidFileChunks{
        "ok clipboardId=bad type=file-chunk fileIndex=1 offset=0 totalSize=4 hex=78",
        "ok clipboardId=bad type=file-chunk fileIndex=0 offset=1 totalSize=4 hex=78",
        "ok clipboardId=bad type=file-chunk fileIndex=0 offset=0 totalSize=5 hex=78",
        "ok clipboardId=bad type=file-chunk fileIndex=0 offset=-1 totalSize=4 hex=78",
        "ok clipboardId=bad type=file-chunk fileIndex=0 offset=0 totalSize=4 hex=zz",
    };
    for (const auto& response : invalidFileChunks) {
        Harness h;
        h.status("bad");
        h.reply(
            0,
            "ok clipboardId=bad type=file ready=1 clipboardFileCount=1 clipboardFile0NameHex=78 clipboardFile0Size=4");
        h.reply(1, response);
        require(h.requests.size() == 2 && h.fileApplications == 0 && h.directories.isEmpty(),
                "invalid file chunk was applied or acknowledged");
    }
    Harness oversized;
    oversized.status("oversized");
    const int bytes = static_cast<int>(logi::flow::kClipboardChunkBytes) + 1;
    oversized.reply(0, textMetadata("oversized", bytes));
    oversized.reply(1, textChunk("oversized", 0, bytes, QByteArray(bytes, 'x')));
    require(oversized.requests.size() == 2 && oversized.textApplications == 0, "oversized chunk was accepted");
}

void staleRepliesAndLocalOwnership() {
    Harness h;
    h.status("old");
    h.status("new", "peer/session-b");
    require(h.requests.size() == 2, "new peer/session did not replace the old transfer");
    h.reply(0, {}, false);
    h.reply(1, textMetadata("new", 1));
    h.reply(2, textChunk("new", 0, 1, "n"));
    require(h.local.text == "n" && h.textApplications == 1, "stale failure reset the replacement transfer");
    h.reply(h.last(), "ok clipboard acknowledged");
    h.status("local-wins", "peer/session-b");
    const auto oldPull = h.last();
    h.local = {{}, {}};  // Even an empty unsupported clear supersedes incoming data.
    h.controller->localChanged();
    h.reply(oldPull, textMetadata("local-wins", 1));
    require(h.last() == oldPull && h.local.text.isEmpty(), "late remote response overwrote a local clear");
    h.status("local-wins", "peer/session-b");
    require(h.last() == oldPull, "superseded daemon update was acknowledged or pulled again");
    h.controller->connectionLost();
    h.status("local-wins", "peer/session-b");
    require(h.requests.size() == oldPull + 2, "connection reset retained obsolete deduplication");
    const auto pending = h.last();
    h.controller->connectionLost();
    h.reply(pending, textMetadata("local-wins", 1));
    require(h.last() == pending, "offline reply restarted an obsolete transfer");
}

void uploadSerializationAndRetry() {
    Harness h;
    h.local.text = "offline";
    h.controller->localChanged();
    require(h.requests.empty(), "offline clipboard was advertised");
    h.status();
    require(h.requests.empty(), "reconnect replayed the offline clipboard automatically");
    h.local.text = "first";
    h.controller->localChanged();
    require(h.command() == *ui::clipboardTextUploadCommand("first"), "text upload grammar changed");
    h.local.text = "second";
    h.controller->localChanged();
    h.local.text = "latest";
    h.controller->localChanged();
    require(h.requests.size() == 1, "local uploads were allowed to race");
    h.reply(0, "ok advertised");
    h.reply(0, "ok advertised");  // Duplicate completion cannot queue another upload.
    QCoreApplication::processEvents();
    require(h.requests.size() == 2 && h.command() == *ui::clipboardTextUploadCommand("latest"),
            "queued upload did not re-read the latest local object");
    h.reply(1, {}, false);
    h.controller->localChanged();
    require(h.requests.size() == 3, "failed upload poisoned signature deduplication");
    h.reply(2, "ok advertised");
    h.controller->localChanged();
    require(h.requests.size() == 3, "successful upload was repeated");
    h.local.text = QByteArray(ui::maximumClipboardTextUploadBytes() + 1, 'x');
    h.controller->localChanged();
    require(h.requests.size() == 3, "oversized text was uploaded");
}

void localFilesAndUrlFallback() {
    Harness h;
    h.status();
    const auto source = h.sourceFile();
    h.local = {{source, QUrl("https://example.invalid/file")}, "fallback"};
    h.controller->localChanged();
    require(h.command() == QString("clipboard format=file file-hex=%1\n")
                               .arg(QString::fromLatin1(source.toLocalFile().toUtf8().toHex())),
            "mixed URL selection changed");
    h.reply(0, "ok advertised");
    h.local = {{QUrl::fromLocalFile(h.root.path())}, {}};
    h.controller->localChanged();
    require(h.requests.size() == 1, "directory upload was accepted");
    const QString link = h.root.filePath("link.txt");
    require(QFile::link(source.toLocalFile(), link), "symlink fixture failed");
    h.local = {{QUrl::fromLocalFile(link)}, {}};
    h.controller->localChanged();
    require(h.requests.size() == 1, "symlink upload was accepted");
    h.local = {{QUrl("https://example.invalid/file")}, "Operation not supported"};
    h.controller->localChanged();
    require(h.command() == *ui::clipboardTextUploadCommand("Operation not supported"), "literal text was suppressed");
}

void unsupportedFilesAreIgnored() {
    Harness h;
    h.status();
    const auto source = h.sourceFile();
    const QString link = h.root.filePath("unsupported-link.txt");
    const QString fifo = h.root.filePath("unsupported-fifo");
    const QString missing = h.root.filePath("missing.txt");
    require(QFile::link(source.toLocalFile(), link), "ignored symlink fixture failed");
    require(::mkfifo(QFile::encodeName(fifo).constData(), 0600) == 0, "ignored FIFO fixture failed");
    const QList<QUrl> ignored{QUrl::fromLocalFile(h.root.path()), QUrl::fromLocalFile(link), QUrl::fromLocalFile(fifo),
                              QUrl::fromLocalFile(missing)};
    h.local = {ignored, "file path fallback must not upload"};
    for (int i = 0; i < 20; ++i)
        h.controller->localChanged();
    require(h.requests.empty() && h.logs.isEmpty(), "ignored file-only selection uploaded or repeatedly warned");

    h.local.urls.prepend(source);
    h.controller->localChanged();
    const auto expected =
        QString("clipboard format=file file-hex=%1\n").arg(QString::fromLatin1(source.toLocalFile().toUtf8().toHex()));
    require(h.requests.size() == 1 && h.command() == expected,
            "unsupported entries blocked a regular file or leaked into the upload");
    for (int i = 0; i < 20; ++i)
        h.controller->localChanged();
    require(h.requests.size() == 1, "mixed selection invalidated its in-flight supported-file upload");
    h.reply(0, "ok advertised");
    QCoreApplication::processEvents();
    h.controller->localChanged();
    require(h.requests.size() == 1 && h.logs == QStringList{"Clipboard upload accepted"},
            "mixed selection kept retrying/warning after its supported upload succeeded");

    Harness changesType;
    changesType.status();
    const auto path = changesType.root.filePath("not-yet-a-file");
    changesType.local = {{QUrl::fromLocalFile(path)}, "not a text fallback"};
    changesType.controller->localChanged();
    require(changesType.requests.empty(), "missing file was advertised");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write("fixture") == 7, "new regular file fixture failed");
    file.close();
    changesType.controller->localChanged();
    require(changesType.requests.size() == 1 && changesType.command().startsWith("clipboard format=file"),
            "ignored-path cache prevented a newly supported regular file from uploading");

    Harness retry;
    retry.status();
    retry.local = {{retry.sourceFile(), QUrl::fromLocalFile(retry.root.path())}, {}};
    retry.controller->localChanged();
    retry.reply(0, {}, false);
    retry.controller->localChanged();
    require(retry.requests.size() == 2 && retry.command().startsWith("clipboard format=file"),
            "filtering unsupported entries suppressed retry of a genuinely failed regular-file upload");
}

void ignoredSelectionCancelsObsoleteWork() {
    Harness h;
    h.status();
    const auto first = h.sourceFile();
    const auto second = h.sourceFile("second.txt");
    h.local = {{first}, {}};
    h.controller->localChanged();
    h.local = {{second}, {}};
    h.controller->localChanged();  // A newer supported selection was queued.
    h.local = {{QUrl::fromLocalFile(h.root.path())}, "unsupported directory fallback"};
    for (int i = 0; i < 20; ++i)
        h.controller->localChanged();
    h.reply(0, "ok advertised");
    QCoreApplication::processEvents();
    require(h.requests.size() == 1, "ignored latest selection replayed an obsolete queued file upload");
    h.local = {{first}, {}};
    h.controller->localChanged();
    require(h.requests.size() == 2, "ignoring unsupported files poisoned later valid upload/retry");

    Harness remote;
    remote.status("incoming");
    remote.local = {{QUrl::fromLocalFile(remote.root.path())}, {}};
    remote.controller->localChanged();
    remote.reply(0, textMetadata("incoming", 1));
    require(remote.requests.size() == 1 && remote.textApplications == 0,
            "ignored local selection allowed an older incoming clipboard to overwrite it");
    remote.status("new-incoming");
    remote.controller->localChanged();  // Same ignored selection, not a new copy.
    remote.reply(1, textMetadata("new-incoming", 1));
    remote.reply(remote.last(), textChunk("new-incoming", 0, 1, "x"));
    require(remote.command() == "clipboard ack clipboardId=new-incoming\n",
            "duplicate ignored-selection events kept canceling a newer remote update");
}

void fileApplicationAndPinning() {
    Harness h;
    const auto ack = h.receiveFiles("files", {{"../same.txt", "one"}, {"same.txt", {}}, {"unicode-é.txt", "two"}});
    require(h.command() == "clipboard ack clipboardId=files\n" && h.fileApplications == 1 && h.local.urls.size() == 3,
            "files were not applied before acknowledgement");
    require(QFileInfo(h.local.urls[0].toLocalFile()).fileName() == "same.txt" &&
                QFileInfo(h.local.urls[1].toLocalFile()).fileName() == "same.txt_1",
            "safe/duplicate file naming changed");
    QFile first(h.local.urls[0].toLocalFile());
    require(first.open(QIODevice::ReadOnly) && first.readAll() == "one", "file contents changed");
    const auto received = h.local.urls;
    const QString directory = h.directories.front();
    h.reply(ack, {}, false);
    h.status("files");
    require(h.command() == "clipboard ack clipboardId=files\n" && h.fileApplications == 1,
            "file ACK retry rematerialized data");
    h.reply(h.last(), "ok clipboard acknowledged");
    h.local.urls.append(h.sourceFile());
    h.controller->localChanged();
    require(h.command().startsWith("clipboard format=file"), "received source was not advertised");
    h.reply(h.last(), {}, false);
    h.local = {{}, "replacement"};
    h.controller->localChanged();
    require(QFileInfo::exists(directory), "uncertain daemon advertisement lost its source files");
    h.reply(h.last(), "ok advertised");
    require(!QFileInfo::exists(directory), "replaced daemon advertisement retained obsolete files");
    require(!received.isEmpty(), "fixture did not receive file URLs");
}

void storageFailuresAndShutdown() {
    for (int mode = 0; mode < 3; ++mode) {
        Harness h;
        h.directorySucceeds = mode != 0;
        h.failSaveAt = mode == 1 ? 2 : -1;
        h.applySucceeds = mode != 2;
        h.receiveFiles("failure", {{"first", {}}, {"second", {}}});
        require(h.requests.size() == 1 && h.local.urls.isEmpty(), "file storage/application failure was acknowledged");
        for (const auto& directory : h.directories)
            require(!QFileInfo::exists(directory), "failed materialization left partial files");
    }
    Harness h;
    h.receiveFiles("pinned", {{"keep.txt", "keep"}});
    const auto path = h.local.urls.front().toLocalFile();
    const auto pendingAck = h.requests.back().complete;
    h.controller.reset();
    require(QFileInfo::exists(path), "controller shutdown deleted an active clipboard source");
    pendingAck(false, {});  // A callback outliving the controller is harmless.
}

void retentionBound() {
    Harness h;
    const auto source = h.sourceFile();
    for (int index = 0; index < 8; ++index) {
        h.receiveFiles(QString("set%1").arg(index), {{"item", {}}});
        h.reply(h.last(), "ok clipboard acknowledged");
        h.local.urls.append(source);
        h.controller->localChanged();
        h.reply(h.last(), {}, false);  // Each uncertain advertisement pins its received source.
    }
    require(h.directories.size() == 8, "retention fixture did not pin eight sets");
    const auto before = h.requests.size();
    h.receiveFiles("overflow", {{"item", {}}});
    require(h.directories.size() == 8 && h.fileApplications == 8 && h.requests.size() == before + 1 &&
                h.command() == "clipboard pull\n",
            "retention bound evicted a pinned set or acknowledged overflow");
    for (const auto& directory : h.directories)
        require(QFileInfo::exists(directory), "pinned directory was evicted");
}

ui::ClipboardPeerStatus target(const QString& id, const QString& connection, const QString& pending = {}) {
    return {true, "daemon\n" + id + '\n' + connection, pending, id, connection};
}

void handoffPinsDestinationAndDoesNotBroadcast() {
    Harness h(true);
    h.controller->setMultiPeerMode(true);
    h.local.text = "authoritative-local";
    h.controller->observeStatus(target("A", "10"));
    h.controller->observeStatus(target("B", "20"));
    h.controller->localChanged();
    require(h.requests.empty(), "status selection or local copy broadcast to an unassigned peer");
    int switched = 0;
    h.controller->publishForHandoff(target("B", "20"), [&] { ++switched; });
    require(h.requests.size() == 1 && h.command().contains("peer-id=B connection=20") &&
                !h.command().contains("peer-id=A") && switched == 0,
            "handoff did not advertise only to its pinned destination before switching");
    h.controller->observeStatus(target("A", "10", "same"));
    require(h.requests.size() == 1, "unrelated peer status started an incoming transfer");
    h.reply(0, "ok");
    require(switched == 1, "handoff did not complete after its advertisement");
    h.local.text = "later-local";
    h.controller->localChanged();
    require(h.requests.size() == 1, "ordinary local change uploaded outside an assigned-edge handoff");
    h.controller->publishForHandoff(target("A", "10"), [&] { ++switched; });
    require(h.command().contains("peer-id=A connection=10"), "next edge retained B's clipboard destination");
    const auto a = h.last();
    h.controller->publishForHandoff(target("B", "21"), [&] { ++switched; });
    const auto b = h.last();
    h.reply(a, "ok");
    require(switched == 1 && h.command().contains("peer-id=B connection=21"),
            "late A upload completion committed B's handoff");
    h.reply(b, "ok");
    require(switched == 2, "replacement destination did not finish its own handoff");
    h.controller->publishForHandoff(target("B", "21"), [&] { ++switched; });
    require(h.last() == b + 1, "same-peer new handoff did not advertise the current local selection");
    h.reply(h.last(), "ok");
    h.readable = false;
    const auto before = h.requests.size();
    h.controller->publishForHandoff(target("A", "10"), [&] { ++switched; });
    require(h.requests.size() == before && switched == 4,
            "missing authoritative read advertised a cached desktop selection");
}

void collidingClipboardIdsAndNoRemoteRelay() {
    Harness h(true);
    h.controller->setMultiPeerMode(true);
    h.controller->setTarget(target("A", "10", "same"));
    const auto a = h.last();
    require(h.command() == "clipboard pull peer-id=A connection=10 clipboardId=same\n",
            "incoming metadata was not bound to peer/session/clipboard ID");
    h.controller->setTarget(target("B", "20", "same"));
    const auto b = h.last();
    h.reply(a, textMetadata("same", 1));
    require(h.last() == b && h.textApplications == 0, "A's colliding clipboard ID was accepted into B");
    h.reply(b, textMetadata("same", 1));
    require(h.command().contains("peer-id=B connection=20 clipboardId=same"),
            "chunk request lost target/clipboard identity");
    h.reply(h.last(), textChunk("same", 0, 1, "B"));
    require(h.textApplications == 1 && h.command() == "clipboard ack clipboardId=same peer-id=B connection=20\n",
            "incoming clipboard application ACK targeted another peer");
    const auto ack = h.last();
    h.controller->setTarget(target("A", "11", "same"));
    const auto newA = h.last();
    h.reply(ack, "ok clipboard acknowledged");
    require(h.last() == newA, "late B ACK affected A's replacement connection");
    int completed = 0;
    const auto before = h.requests.size();
    h.controller->publishForHandoff(target("A", "11"), [&] { ++completed; });
    require(h.requests.size() == before && completed == 1,
            "B's desktop selection was automatically relayed to A during switching");
    h.local.text = "new-local-copy";
    h.controller->localChanged();
    require(h.requests.size() == before, "local copy was continuously sent in multi-peer mode");
    h.controller->publishForHandoff(target("A", "11"), [&] { ++completed; });
    require(h.requests.size() == before + 1 && h.command().contains("peer-id=A connection=11"),
            "new authoritative local selection was not eligible for the assigned destination");
}

void handoffWaitsForLatestLocalSelection() {
    Harness h(true);
    h.controller->setMultiPeerMode(true);
    h.local.text = "first-copy";
    int switched = 0;
    h.controller->publishForHandoff(target("A", "1"), [&] { ++switched; });
    h.local.text = "newer-copy";
    h.controller->localChanged();
    require(h.requests.size() == 1, "local selection change overlapped uploads");
    h.reply(0, "ok");
    QCoreApplication::processEvents();
    require(switched == 0 && h.requests.size() == 2 && h.command().contains("peer-id=A connection=1"),
            "physical handoff proceeded before its newer authoritative local selection was advertised");
    h.reply(1, "ok");
    require(switched == 1, "latest local selection did not complete the pinned handoff");
}

void clipboardSelectionAndAckGenerations() {
    Harness h(true);
    h.controller->setMultiPeerMode(true);
    h.controller->setTarget(target("A", "1", "old"));
    const auto old = h.last();
    h.controller->observeStatus(target("A", "1", "new"));
    const auto current = h.last();
    require(current != old && h.command().contains("clipboardId=new"),
            "new clipboard generation did not cancel in-flight old metadata");
    h.reply(old, textMetadata("old", 1));
    require(h.last() == current && h.textApplications == 0, "stale clipboard generation reached desktop application");
    h.reply(current, textMetadata("new", 1));
    h.reply(h.last(), textChunk("new", 0, 1, "x"));
    const auto applied = h.textApplications;
    h.reply(h.last(), "ok clipboard acknowledged peer-id=B connection=1");
    h.controller->observeStatus(target("A", "1", "new"));
    require(h.command() == "clipboard ack clipboardId=new peer-id=A connection=1\n" && h.textApplications == applied,
            "wrong-peer ACK committed A's update or repeated desktop application");
    h.reply(h.last(), "ok clipboard acknowledged peer-id=A connection=2");
    h.controller->observeStatus(target("A", "1", "new"));
    require(h.command().startsWith("clipboard ack ") && h.textApplications == applied,
            "wrong-connection ACK committed the clipboard generation");
    h.reply(h.last(), "ok clipboard acknowledged peer-id=A connection=1");
    const auto count = h.requests.size();
    h.controller->observeStatus(target("A", "1", "new"));
    require(h.requests.size() == count, "matching scoped ACK was not retained");
}
}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    try {
        textAssemblyAndAckRetry();
        largeTextAndApplyFailure();
        nativeFocusAndConfirmation();
        deferredLocalCopyWins();
        portalLocalChangesDoNotWaitForIncomingApplication();
        fileConfirmationAndStaleDesktopCallbacks();
        invalidRemoteResponses();
        staleRepliesAndLocalOwnership();
        uploadSerializationAndRetry();
        localFilesAndUrlFallback();
        unsupportedFilesAreIgnored();
        ignoredSelectionCancelsObsoleteWork();
        fileApplicationAndPinning();
        storageFailuresAndShutdown();
        retentionBound();
        handoffPinsDestinationAndDoesNotBroadcast();
        collidingClipboardIdsAndNoRemoteRelay();
        handoffWaitsForLatestLocalSelection();
        clipboardSelectionAndAckGenerations();
    } catch (const std::exception& error) {
        std::cerr << "Clipboard controller test failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
