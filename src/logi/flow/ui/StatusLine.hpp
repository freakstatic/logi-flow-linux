#pragma once

#include "logi/flow/control/FlowStatus.hpp"

#include <QMap>
#include <QString>

namespace logi::flow::ui {

[[nodiscard]] QMap<QString, QString> parseStatusLine(const QString& line);
[[nodiscard]] control::FlowStatus parseFlowStatus(const QMap<QString, QString>& fields);

}  // namespace logi::flow::ui
