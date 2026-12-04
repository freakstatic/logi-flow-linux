#pragma once

#include <QString>

#include <functional>
#include <optional>

class QWidget;

namespace logi::flow::ui {

class DaemonControlClient;

[[nodiscard]] std::optional<QString> runAddComputerDialog(QWidget* parent, DaemonControlClient* controlClient,
                                                          quint16 controlPort, const QString& daemonInstance,
                                                          std::function<QString()> currentDaemonInstance);

}
