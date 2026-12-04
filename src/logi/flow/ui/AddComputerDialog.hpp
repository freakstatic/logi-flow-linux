// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QString>

#include <functional>
#include <optional>

class QWidget;

namespace logi::flow::ui {

class DaemonControlClient;

// Modal dialog that discovers Flow peers via the daemon's `scan` control
// command or accepts a manual unicast IPv4 address. Returns the validated
// IPv4 address string on acceptance, or std::nullopt on cancel / invalid input.
[[nodiscard]] std::optional<QString> runAddComputerDialog(QWidget* parent, DaemonControlClient* controlClient,
                                                          quint16 controlPort, const QString& daemonInstance,
                                                          std::function<QString()> currentDaemonInstance);

}  // namespace logi::flow::ui
