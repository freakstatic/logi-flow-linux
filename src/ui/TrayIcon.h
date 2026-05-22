#ifndef LOGI_TRAY_ICON_H
#define LOGI_TRAY_ICON_H

#include <QSystemTrayIcon>
#include <QMenu>

namespace logi {

class MainWindow;

/// System tray icon with quick actions.
class TrayIcon : public QObject {
    Q_OBJECT

public:
    explicit TrayIcon(MainWindow *window, QObject *parent = nullptr);

    void show();

    void setFlowConnected(bool connected);

private slots:
    void onActivated(QSystemTrayIcon::ActivationReason reason);

private:
    MainWindow *m_window;
    QSystemTrayIcon *m_tray;
    QMenu *m_menu;
    QAction *m_showAction;
    QAction *m_advertiseAction;
    QAction *m_unpairAction;
    QAction *m_quitAction;
    bool m_flowConnected = false;
};

} // namespace logi

#endif // LOGI_TRAY_ICON_H
