#pragma once

#include <QIcon>

namespace logi::flow::ui {

enum class TrayIconState {
    Disconnected,
    Connected,
    Paused
};

[[nodiscard]] QIcon appIcon();
[[nodiscard]] QIcon trayStatusIcon(TrayIconState state);

}
