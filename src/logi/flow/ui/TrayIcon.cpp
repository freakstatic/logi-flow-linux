#include "logi/flow/ui/TrayIcon.hpp"

#include "logi/flow/ui/MainWindow.hpp"

#include <QAction>
#include <QApplication>

namespace logi::flow::ui {

TrayIcon::TrayIcon(MainWindow* window, QObject* parent)
    : QObject(parent), _window(window), _menu(std::make_unique<QMenu>()) {
    _show_action = _menu->addAction(tr("Show Logi Flow"));
    _menu->addSeparator();
    _advertise_action = _menu->addAction(tr("Advertise (30s)"));
    _menu->addSeparator();
    _unpair_action = _menu->addAction(tr("Unpair"));
    _menu->addSeparator();
    _quit_action = _menu->addAction(tr("Quit"));

    _tray = new QSystemTrayIcon(this);
    _tray->setContextMenu(_menu.get());
    _tray->setIcon(QIcon::fromTheme("input-mouse"));
    _tray->setToolTip(tr("Logi Flow for Linux — disconnected"));

    connect(_tray, &QSystemTrayIcon::activated, this, &TrayIcon::onActivated);
    connect(_show_action, &QAction::triggered, this, [this]() {
        if (_window) {
            _window->show();
            _window->raise();
            _window->activateWindow();
        }
    });
    connect(_advertise_action, &QAction::triggered, this, [this]() {
        if (_window) {
            _window->onAdvertise();
        }
    });
    connect(_unpair_action, &QAction::triggered, this, [this]() {
        if (_window) {
            _window->onUnpair();
        }
    });
    connect(_quit_action, &QAction::triggered, qApp, &QApplication::quit);

    // Listen for status updates
    if (_window) {
        connect(_window, &MainWindow::statusUpdated, this,
                [this](const DaemonStatus& status, const PeerTopology& topology) {
                    _unpair_action->setVisible(!status.multiPeer());
                    _unpair_action->setEnabled(status.daemonAvailable && status.paired && status.peers.size() <= 1);
                    _advertise_action->setText(status.multiPeer() ? tr("Add computer…") : tr("Advertise (30s)"));
                    _advertise_action->setEnabled(status.daemonAvailable && !status.advertising &&
                                                  (!status.multiPeer() || status.peers.size() < 2));
                    if (status.multiPeer()) {
                        QStringList peers;
                        bool ready = false;
                        for (const auto& peer : status.peers) {
                            ready |= peer.connected && peer.paired && peer.ready;
                            peers.append(tr("%1: %2").arg(
                                peer.hostName.isEmpty() ? peer.address : peer.hostName,
                                !status.daemonAvailable ? tr("unknown")
                                : !peer.enabled         ? tr("disabled")
                                : peer.connected        ? peer.ready && peer.paired ? tr("ready") : tr("connecting")
                                       : peer.paired ? tr("offline (pairing saved)")
                                                        : tr("not paired")));
                        }
                        setFlowConnected(status.daemonAvailable && ready);
                        _tray->setToolTip(tr("Logi Flow") + '\n' + peers.join('\n'));
                        return;
                    }
                    const auto& peer = topology.primary ? *topology.primary : status.peer;
                    const auto& peerAddress = peer.address;
                    QString peerDisplay = peer.hostName;
                    if (peerDisplay.isEmpty())
                        peerDisplay = peerAddress;
                    else if (!peerAddress.isEmpty() && peerDisplay != peerAddress)
                        peerDisplay += QString(" @ %1").arg(peerAddress);
                    if (peerDisplay.isEmpty())
                        peerDisplay = tr("saved peer");
                    setFlowConnected(status.daemonAvailable && status.connected && status.ready);
                    if (!status.daemonAvailable) {
                        _tray->setToolTip(tr("Logi Flow — local service unavailable; peer status unknown"));
                    } else if (status.connected && status.ready) {
                        _tray->setToolTip(tr("Logi Flow — connected to %1").arg(peerDisplay));
                    } else if (status.connected) {
                        _tray->setToolTip(tr("Logi Flow — connecting to %1").arg(peerDisplay));
                    } else if (status.paired) {
                        _tray->setToolTip(tr("Logi Flow — %1 offline (pairing saved)").arg(peerDisplay));
                    } else {
                        _tray->setToolTip(tr("Logi Flow — disconnected"));
                    }
                });
    }
}

void TrayIcon::show() {
    _tray->show();
}

TrayIcon::~TrayIcon() = default;

void TrayIcon::setFlowConnected(bool connected) {
    if (connected == _flow_connected) {
        return;
    }
    _flow_connected = connected;

    if (connected) {
        _tray->setIcon(QIcon::fromTheme("network-transmit-receive", QIcon::fromTheme("input-mouse")));
    } else {
        _tray->setIcon(QIcon::fromTheme("input-mouse"));
    }
}

void TrayIcon::onActivated(QSystemTrayIcon::ActivationReason reason) {
    if (reason == QSystemTrayIcon::Trigger && _window) {
        _show_action->trigger();
    }
}

}  // namespace logi::flow::ui
