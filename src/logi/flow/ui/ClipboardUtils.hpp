#pragma once

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QString>
#include <QUrl>

#include <cstdint>

namespace logi::flow::ui {

[[nodiscard]] QByteArray trimmedPlainTextClipboardBytes(QByteArray data);
[[nodiscard]] QString safeReceivedFileName(QString remoteName);
[[nodiscard]] QString clipboardFileSignature(const QList<QUrl>& urls);
[[nodiscard]] bool decodeHexField(const QString& field, QByteArray* decoded);
[[nodiscard]] bool parseBoundedInteger(const QString& value, std::uint64_t maximum, int* parsed);
[[nodiscard]] bool clipboardFilePullNeedsRetry(const QMap<QString, QString>& statusFields);

}  // namespace logi::flow::ui
