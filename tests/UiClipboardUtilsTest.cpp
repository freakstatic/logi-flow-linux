#include "logi/flow/ui/ClipboardUtils.hpp"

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

    require(ui::clipboardFilePullNeedsRetry({{QStringLiteral("type"), QStringLiteral("file")},
                                             {QStringLiteral("ready"), QStringLiteral("0")}}),
            "incomplete file clipboard was not marked for a status-poll retry");
    require(!ui::clipboardFilePullNeedsRetry({{QStringLiteral("type"), QStringLiteral("file")},
                                              {QStringLiteral("ready"), QStringLiteral("1")}}),
            "ready file clipboard was incorrectly marked for retry");
    require(!ui::clipboardFilePullNeedsRetry({{QStringLiteral("type"), QStringLiteral("text")},
                                              {QStringLiteral("ready"), QStringLiteral("0")}}),
            "text clipboard was incorrectly treated as a file metadata retry");
}

}  // namespace

int main() {
    try {
        testClipboardTextAndNames();
        testClipboardFieldValidation();
    } catch (const std::exception& exception) {
        std::cerr << "UI clipboard utility test failed: " << exception.what() << "\n";
        return 1;
    }
    return 0;
}
