#pragma once

#include <QMenu>
#include <QPointer>
#include <QSystemTrayIcon>

namespace logi::flow::ui {

class MainWindow;

/// System tray icon with quick actions.
class TrayIcon : public QObject {
    Q_OBJECT

public:
    explicit TrayIcon(MainWindow* window, QObject* parent = nullptr);

    void show();

    void setFlowConnected(bool connected);

private slots:
    void onActivated(QSystemTrayIcon::ActivationReason reason);

private:
    QPointer<MainWindow> m_window;
    QSystemTrayIcon* m_tray = nullptr;
    QMenu* m_menu = nullptr;
    QAction* m_showAction = nullptr;
    QAction* m_advertiseAction = nullptr;
    QAction* m_unpairAction = nullptr;
    QAction* m_quitAction = nullptr;
    bool m_flowConnected = false;
};

}  // namespace logi::flow::ui
