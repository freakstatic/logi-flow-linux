#pragma once

#include "logi/flow/ui/AppIcons.hpp"

#include <QMenu>
#include <QPointer>
#include <QSystemTrayIcon>

#include <memory>

namespace logi::flow::ui {

class MainWindow;

class TrayIcon : public QObject {
    Q_OBJECT

public:
    explicit TrayIcon(MainWindow* window, QObject* parent = nullptr);
    ~TrayIcon() override;

    void show();

    void setIconState(TrayIconState state);

private slots:
    void onActivated(QSystemTrayIcon::ActivationReason reason);

private:
    QPointer<MainWindow> _window;
    QSystemTrayIcon* _tray{nullptr};
    std::unique_ptr<QMenu> _menu;
    QAction* _show_action{nullptr};
    QAction* _flow_toggle_action{nullptr};
    QAction* _resume_edges_action{nullptr};
    QAction* _advertise_action{nullptr};
    QAction* _settings_action{nullptr};
    QAction* _unpair_action{nullptr};
    QAction* _quit_action{nullptr};
    TrayIconState _icon_state{TrayIconState::Disconnected};
    bool _flow_enabled{true};
};

}
