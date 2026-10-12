#include "logi/flow/ui/ClipboardUtils.hpp"

#include <QDateTime>
#include <QFileInfo>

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

}  // namespace logi::flow::ui
