#include "logi/flow/ui/ClipboardUtils.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <iostream>
#include <stdexcept>

namespace {

namespace ui = logi::flow::ui;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void testClipboardTextAndNames() {
    require(ui::trimmedPlainTextClipboardBytes(QByteArray("hello\0\0", 7)) == QByteArray("hello"),
            "trailing clipboard NUL bytes were not trimmed");
    require(ui::safeReceivedFileName(QStringLiteral("../../secret.txt")) == QStringLiteral("secret.txt"),
            "remote path components were not removed");
    require(ui::safeReceivedFileName(QStringLiteral("..")) == QStringLiteral("received-file"),
            "dot path was not replaced with a safe filename");
    require(ui::safeReceivedFileName(QStringLiteral("a/b\nname")) == QStringLiteral("b_name"),
            "control characters were not sanitized");

    const QString longName(300, QLatin1Char('x'));
    const QString safeName = ui::safeReceivedFileName(longName);
    require(safeName.toUtf8().size() <= 240, "received filename exceeded the configured UTF-8 byte bound");
}

void testClipboardFieldValidation() {
    QByteArray decoded;
    require(ui::decodeHexField(QStringLiteral("48656C6C6F"), &decoded) && decoded == "Hello",
            "valid uppercase hex field did not decode");
    require(!ui::decodeHexField(QStringLiteral("123"), &decoded), "odd-length hex field was accepted");
    require(!ui::decodeHexField(QStringLiteral("12xz"), &decoded), "non-hex field was accepted");

    int parsed = -1;
    require(ui::parseBoundedInteger(QStringLiteral("64"), 64, &parsed) && parsed == 64,
            "value at the integer bound was rejected");
    require(!ui::parseBoundedInteger(QStringLiteral("65"), 64, &parsed), "value above integer bound was accepted");
    require(!ui::parseBoundedInteger(QStringLiteral("-1"), 64, &parsed), "negative integer was accepted");
    require(!ui::parseBoundedInteger(QStringLiteral("4x"), 64, &parsed), "malformed integer was accepted");

    require(ui::clipboardFilePullNeedsRetry(
                {{QStringLiteral("type"), QStringLiteral("file")}, {QStringLiteral("ready"), QStringLiteral("0")}}),
            "incomplete file clipboard was not marked for a status-poll retry");
    require(!ui::clipboardFilePullNeedsRetry(
                {{QStringLiteral("type"), QStringLiteral("file")}, {QStringLiteral("ready"), QStringLiteral("1")}}),
            "ready file clipboard was incorrectly marked for retry");
    require(!ui::clipboardFilePullNeedsRetry(
                {{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("ready"), QStringLiteral("0")}}),
            "text clipboard was incorrectly treated as a file metadata retry");
}

void testGnomeCopiedFilesClipboardData() {
    const QUrl first = QUrl::fromLocalFile(QStringLiteral("/tmp/received/image.png"));
    const auto single = ui::gnomeCopiedFilesClipboardData({first});
    require(single == "copy\nfile:///tmp/received/image.png",
            "GNOME file clipboard differs from Nautilus' copy/URI layout");

    const QList<QUrl> urls{first, QUrl::fromLocalFile(QString::fromUtf8("/tmp/received/space # % café.png")),
                           QUrl::fromLocalFile(QStringLiteral("/tmp/received/line\nbreak.txt"))};
    const auto data = ui::gnomeCopiedFilesClipboardData(urls);
    // Mirror Nautilus 42's g_strsplit(data, "\n", 0): empty trailing lines
    // are not discarded and would become a failing extra GFile source.
    const auto lines = data.split('\n');
    require(lines.size() == urls.size() + 1 && lines[0] == "copy",
            "GNOME file clipboard contains an extra empty source URI");
    require(!data.endsWith('\n') && !data.contains('\r') && !data.contains('\0'),
            "GNOME file clipboard contains a terminator interpreted as URI data");
    for (int i = 0; i < urls.size(); ++i) {
        require(!lines[i + 1].isEmpty() && QUrl::fromEncoded(lines[i + 1]) == urls[i],
                "GNOME source URI was empty or did not round-trip");
    }
    require(lines[2].contains("%20") && lines[2].contains("%23") && lines[2].contains("%25") &&
                lines[2].contains("%C3%A9") && lines[3].contains("%0A"),
            "GNOME file clipboard did not escape special characters as URI bytes");
    require(ui::gnomeCopiedFilesClipboardData({}) == "copy", "empty GNOME clipboard invented an empty URI");
}

void testTransferFailureAndCancellation() {
    ui::ClipboardTransferState state;
    require(state.beginRemote("one") && state.pulling(), "remote pull did not start");
    const auto oldGeneration = state.generation();
    state.localChanged("two");
    require(!state.pulling() && !state.acknowledging(), "local change left transfer flags set");
    require(!state.acceptsRemote(oldGeneration), "stale socket reply survived local cancellation");
    require(!state.beginRemote("one") && !state.beginRemote("two"),
            "superseded current/pending update could overwrite local clipboard on next status poll");
    require(state.beginRemote("three"), "a newer remote update was incorrectly blocked");

    // Refusal, timeout, empty response, overflow and ordinary transport errors
    // all pass a failed response through the production completion controller.
    for (int failure = 0; failure < 5; ++failure) {
        const auto generation = state.generation();
        ui::ClipboardControlRequest request(true, generation);
        require(request.complete(state, false, {}) == ui::ClipboardControlRequest::Result::Failure,
                "transport failure did not reach the controller failure path");
        require(!state.pulling() && !state.acknowledging() && state.remoteId().isEmpty(),
                "failed pull left controller wedged");
        require(!state.acceptsRemote(generation), "failed socket's late callback remained current");
        require(state.beginRemote("three") && state.pulling(), "failed pull could not retry pending data");
        const auto retryGeneration = state.generation();
        require(request.complete(state, true, "ok late") == ui::ClipboardControlRequest::Result::AlreadyCompleted &&
                    state.acceptsRemote(retryGeneration),
                "error followed by disconnected completed twice/reset the retry");
    }
    state.remoteApplied();
    require(state.acknowledging() && !state.pulling(), "applied data did not authorize ack");
    ui::ClipboardControlRequest ackRequest(true, state.generation());
    require(ackRequest.complete(state, false, {}) == ui::ClipboardControlRequest::Result::Failure,
            "ack refusal was not terminal");
    require(state.beginRemote("three") && state.acknowledging() && !state.pulling(),
            "ack transport failure forced a second clipboard application");
    require(!state.acknowledge("okay") && state.beginRemote("three"), "malformed ack discarded update");
    require(!state.acknowledge("ok clipboard acknowledged extra") && state.beginRemote("three"),
            "ack prefix accepted as exact acknowledgement");
    require(state.acknowledge("ok clipboard acknowledged\n"), "exact ack was not accepted");
    require(!state.beginRemote("three"), "acknowledged remote update was downloaded twice");
    state.resetConnection();
    require(state.beginRemote("three"), "peer change/reconnect retained old remote deduplication");
    ui::ClipboardControlRequest staleRequest(true, state.generation());
    state.localChanged("three");
    require(state.beginRemote("four"), "new remote transfer did not start after local change");
    const auto currentGeneration = state.generation();
    require(staleRequest.complete(state, false, {}) == ui::ClipboardControlRequest::Result::Stale &&
                state.acceptsRemote(currentGeneration),
            "obsolete error reset a new remote transfer");
}

void testUploadDeduplicationAndSize() {
    ui::ClipboardTransferState state;
    auto token = state.beginUpload("text-signature");
    require(token != 0 && state.beginUpload("text-signature") == 0, "in-flight upload was not deduplicated");
    ui::ClipboardControlRequest uploadRequest(false, state.generation(), token);
    require(
        uploadRequest.complete(state, true, "error rejected") == ui::ClipboardControlRequest::Result::UploadRejected,
        "rejected upload was accepted");
    token = state.beginUpload("text-signature");
    require(token != 0, "failed upload suppressed identical retry");
    require(state.finishUpload(token, true) && state.beginUpload("text-signature") == 0,
            "successful upload did not commit deduplication");
    require(!state.finishUpload(token, true), "duplicate completion mutated committed state");

    const auto stale = state.beginUpload("older");
    state.localChanged({});
    const auto newer = state.beginUpload("newer");
    require(!state.finishUpload(stale, true), "old success response committed after local change");
    require(state.finishUpload(newer, true), "current upload success was ignored");
    state.resetConnection();
    require(state.beginUpload("newer") != 0, "reconnect suppressed same content to a new peer");
    const auto disconnected = state.beginUpload("disconnected");
    state.resetConnection();
    require(!state.finishUpload(disconnected, true), "late success from old connection committed deduplication");

    const QByteArray maximum(ui::maximumClipboardTextUploadBytes(), 'x');
    const auto command = ui::clipboardTextUploadCommand(maximum);
    require(command && command->toUtf8().size() <= ui::kClipboardControlCommandBytes,
            "largest advertised text payload exceeds full command limit");
    require(!ui::clipboardTextUploadCommand(maximum + 'x'), "hex expansion/command overhead was not bounded");
    require(!ui::clipboardTextUploadCommand({}), "unsupported empty clear generated a command");
    require(ui::clipboardTextUploadCommand("Operation not supported").has_value(),
            "legitimate clipboard text was specially discarded");
}

void testFileWriteFailures() {
    for (int failure = 0; failure < 4; ++failure) {
        int writes = 0;
        int commits = 0;
        const bool result = ui::writeClipboardFile("abc", {[failure] { return failure != 0; },
                                                           [&](const QByteArray& bytes) -> qint64 {
                                                               ++writes;
                                                               return failure == 1 ? bytes.size() - 1 : bytes.size();
                                                           },
                                                           [&] {
                                                               ++commits;
                                                               return failure != 2;
                                                           }});
        require(result == (failure == 3), "file open/short-write/commit result was ignored");
        require(writes == (failure == 0 ? 0 : 1), "write ran after open failure");
        require(commits == (failure < 2 ? 0 : 1), "commit ran after short write/open failure");
    }
}

void testMaterializationAndApplication() {
    // Only private synthetic files are written. The apply callback records URLs;
    // no QGuiApplication, QClipboard, daemon, network, or desktop is involved.
    QTemporaryDir sandbox(QStringLiteral("/tmp/opencode/ui-clipboard-test-XXXXXX"));
    require(sandbox.isValid(), "private synthetic test directory could not be created");
    const QVector<ui::ReceivedClipboardFile> files{{"../same", "first"}, {"same", "second"}, {"empty", {}}};
    for (int failure = 0; failure < 6; ++failure) {
        ui::ClipboardTransferState state;
        require(state.beginRemote("files"), "file controller did not start");
        QString directoryPath;
        QList<QUrl> appliedUrls;
        int saves = 0;
        int applications = 0;
        ui::ClipboardFileOperations operations;
        operations.createDirectory = [&]() -> std::unique_ptr<QTemporaryDir> {
            if (failure == 0)
                return nullptr;
            if (failure == 1)
                return std::make_unique<QTemporaryDir>(sandbox.path() + "/absent/invalid-XXXXXX");
            auto directory = std::make_unique<QTemporaryDir>(sandbox.path() + "/received-XXXXXX");
            directoryPath = directory->path();
            return directory;
        };
        operations.save = [&](const QString& path, const QByteArray& data) {
            ++saves;
            if (failure == 2 && saves == 2)
                return false;
            if (failure == 4 && saves == 1)
                state.localChanged("files");
            QSaveFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
        };
        operations.apply = [&](const QList<QUrl>& urls) {
            ++applications;
            appliedUrls = urls;
            for (const auto& url : urls)
                require(QFileInfo(url.toLocalFile()).isFile(), "clipboard application preceded materialization");
            return failure != 3;
        };
        auto directory = ui::materializeClipboardFiles(state, files, operations);
        if (failure < 5) {
            require(!directory && !state.acknowledging() && !state.pulling(),
                    "failed/cancelled materialization authorized ack or wedged state");
            require(directoryPath.isEmpty() || !QFileInfo::exists(directoryPath), "partial files leaked on failure");
            require(applications == (failure == 3 ? 1 : 0), "partial/cancelled file set reached clipboard");
            if (failure != 4)
                require(state.beginRemote("files"), "save/application failure discarded daemon pending retry");
            continue;
        }
        require(directory && state.acknowledging() && applications == 1 && saves == files.size(),
                "complete file set was not applied exactly once before ack");
        require(appliedUrls.size() == files.size() && appliedUrls[0] != appliedUrls[1],
                "duplicate filenames lost a received file");
        QFile first(appliedUrls[0].toLocalFile());
        require(first.open(QIODevice::ReadOnly) && first.readAll() == "first", "materialized bytes changed");
        require(QFileInfo(appliedUrls[2].toLocalFile()).size() == 0, "empty regular file was lost");
        require(ui::clipboardUrlsReferenceDirectory(appliedUrls, directory->path()), "clipboard source was not pinned");
        require(!ui::clipboardUrlsReferenceDirectory({QUrl::fromLocalFile(directory->path() + "-other/file")},
                                                     directory->path()),
                "directory sibling incorrectly pinned");
        // Advertising a mixed selection must keep the old source alive while
        // the clipboard itself moves to another file set.
        QList<QUrl> mixed{QUrl::fromLocalFile(sandbox.path() + "/other"), appliedUrls[0]};
        require(ui::clipboardUrlsReferenceDirectory(mixed, directory->path()),
                "mixed upload invalidated received source");
        require(state.acknowledge("ok clipboard acknowledged"), "successful applied file set could not ack");
    }
    ui::ClipboardTransferState state;
    require(state.beginRemote("unsupported"), "empty-list test could not start");
    require(!ui::materializeClipboardFiles(state, {}, {}) && !state.acknowledging(),
            "empty unsupported file list was acknowledged");
}

}  // namespace

int main() {
    try {
        testClipboardTextAndNames();
        testClipboardFieldValidation();
        testGnomeCopiedFilesClipboardData();
        testTransferFailureAndCancellation();
        testUploadDeduplicationAndSize();
        testFileWriteFailures();
        testMaterializationAndApplication();
    } catch (const std::exception& exception) {
        std::cerr << "UI clipboard utility test failed: " << exception.what() << "\n";
        return 1;
    }
    return 0;
}
