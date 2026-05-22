#include "ui/TrayIcon.h"
#include "ui/MainWindow.h"

#include <QApplication>
#include <QAction>

namespace logi {

TrayIcon::TrayIcon(MainWindow *window, QObject *parent)
    : QObject(parent)
    , m_window(window)
{
    m_menu = new QMenu(qobject_cast<QWidget *>(window));

    m_showAction = m_menu->addAction(tr("Show Logi Flow"));
    m_menu->addSeparator();
    m_advertiseAction = m_menu->addAction(tr("Advertise (30s)"));
    m_menu->addSeparator();
    m_unpairAction = m_menu->addAction(tr("Unpair"));
    m_menu->addSeparator();
    m_quitAction = m_menu->addAction(tr("Quit"));

    m_tray = new QSystemTrayIcon(this);
    m_tray->setContextMenu(m_menu);
    m_tray->setIcon(QIcon::fromTheme("input-mouse"));
    m_tray->setToolTip(tr("Logi Flow for Linux — disconnected"));

    connect(m_tray, &QSystemTrayIcon::activated, this, &TrayIcon::onActivated);
    connect(m_showAction, &QAction::triggered, this, [this]() {
        if (m_window) {
            m_window->show();
            m_window->raise();
            m_window->activateWindow();
        }
    });
    connect(m_advertiseAction, &QAction::triggered, this, [this]() {
        if (m_window) m_window->onAdvertise();
    });
    connect(m_unpairAction, &QAction::triggered, this, [this]() {
        if (m_window) m_window->onUnpair();
    });
    connect(m_quitAction, &QAction::triggered, qApp, &QApplication::quit);

    // Listen for status updates
    if (m_window) {
        connect(m_window, &MainWindow::statusUpdated, this,
                [this](bool connected, const QString &peer, const QString &) {
                    setFlowConnected(connected);
                    if (connected) {
                        m_tray->setToolTip(tr("Logi Flow — connected to %1").arg(peer));
                    } else {
                        m_tray->setToolTip(tr("Logi Flow — disconnected"));
                    }
                });
    }
}

void TrayIcon::show()
{
    m_tray->show();
}

void TrayIcon::setFlowConnected(bool connected)
{
    if (connected == m_flowConnected) return;
    m_flowConnected = connected;

    if (connected) {
        m_tray->setIcon(QIcon::fromTheme("network-transmit-receive", QIcon::fromTheme("input-mouse")));
    } else {
        m_tray->setIcon(QIcon::fromTheme("input-mouse"));
    }
}

void TrayIcon::onActivated(QSystemTrayIcon::ActivationReason reason)
{
    if (reason == QSystemTrayIcon::Trigger) {
        m_showAction->trigger();
    }
}

} // namespace logi
