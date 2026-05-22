#pragma once

#include <QMap>
#include <QString>

namespace logi::flow::ui {

[[nodiscard]] QMap<QString, QString> parseStatusLine(const QString& line);

}  // namespace logi::flow::ui
