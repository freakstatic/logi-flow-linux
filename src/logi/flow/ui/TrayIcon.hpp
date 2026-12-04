#pragma once

#include <QMenu>
#include <QPointer>
#include <QSystemTrayIcon>

#include <memory>

namespace logi::flow::ui {

class MainWindow;

/// System tray icon with quick actions.
class TrayIcon : public QObject {
    Q_OBJECT

public:
    explicit TrayIcon(MainWindow* window, QObject* parent = nullptr);
    ~TrayIcon() override;

    void show();

    void setFlowConnected(bool connected);

private slots:
    void onActivated(QSystemTrayIcon::ActivationReason reason);

private:
    QPointer<MainWindow> _window;
    QSystemTrayIcon* _tray = nullptr;
    std::unique_ptr<QMenu> _menu;
    QAction* _show_action = nullptr;
    QAction* _advertise_action = nullptr;
    QAction* _unpair_action = nullptr;
    QAction* _quit_action = nullptr;
    bool _flow_connected = false;
};

}  // namespace logi::flow::ui
