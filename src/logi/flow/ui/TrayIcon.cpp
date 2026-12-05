#include "logi/flow/ui/TrayIcon.hpp"

#include "logi/flow/ui/MainWindow.hpp"

#include <QAction>
#include <QApplication>

namespace logi::flow::ui {

TrayIcon::TrayIcon(MainWindow* window, QObject* parent)
    : QObject(parent), _window(window), _tray(new QSystemTrayIcon(this)), _menu(std::make_unique<QMenu>()) {
    _show_action = _menu->addAction(tr("Show Logi Flow"));
    _menu->addSeparator();
    _flow_toggle_action = _menu->addAction(tr("Pause Flow"));
    _resume_edges_action = _menu->addAction(tr("Resume screen edges"));
    _resume_edges_action->setVisible(false);
    _menu->addSeparator();
    _advertise_action = _menu->addAction(tr("Add computer…"));
    _settings_action = _menu->addAction(tr("Settings…"));
    _unpair_action = _menu->addAction(tr("Unpair"));
    _menu->addSeparator();
    _quit_action = _menu->addAction(tr("Quit"));

    _tray->setContextMenu(_menu.get());
    _tray->setIcon(trayStatusIcon(_icon_state));
    _tray->setToolTip(tr("Logi Flow for Linux — disconnected"));

    connect(_menu.get(), &QMenu::aboutToShow, this, [this]() {
        if (!_window)
            return;
        _show_action->setText(_window->isVisible() ? tr("Hide Logi Flow") : tr("Show Logi Flow"));
        const bool canRetry = _window->canRetryAutomaticEdges();
        _resume_edges_action->setVisible(canRetry);
        _resume_edges_action->setEnabled(canRetry);
    });
    connect(_tray, &QSystemTrayIcon::activated, this, &TrayIcon::onActivated);
    connect(_show_action, &QAction::triggered, this, [this]() {
        if (!_window)
            return;
        if (_window->isVisible() && _window->isActiveWindow()) {
            _window->hide();
        } else {
            _window->show();
            _window->raise();
            _window->activateWindow();
        }
    });
    connect(_flow_toggle_action, &QAction::triggered, this, [this]() {
        if (!_window)
            return;
        if (_flow_enabled)
            _window->onDisable();
        else
            _window->onEnable();
    });
    connect(_resume_edges_action, &QAction::triggered, this, [this]() {
        if (_window)
            _window->retryAutomaticEdges();
    });
    connect(_advertise_action, &QAction::triggered, this, [this]() {
        if (_window) {
            _window->show();
            _window->raise();
            _window->activateWindow();
            _window->onAdvertise();
        }
    });
    connect(_settings_action, &QAction::triggered, this, [this]() {
        if (_window)
            _window->openSettings();
    });
    connect(_unpair_action, &QAction::triggered, this, [this]() {
        if (_window) {
            _window->onUnpair();
        }
    });
    connect(_quit_action, &QAction::triggered, qApp, &QApplication::quit);

    if (_window) {
        connect(
            _window, &MainWindow::statusUpdated, this,
            [this](const DaemonStatus& status, const PeerTopology& topology) {
                _flow_enabled = status.flowEnabled;
                _flow_toggle_action->setEnabled(status.daemonAvailable);
                _flow_toggle_action->setText(status.flowEnabled ? tr("Pause Flow") : tr("Enable Flow"));
                const bool canRetry = _window && _window->canRetryAutomaticEdges();
                _resume_edges_action->setVisible(canRetry);
                _resume_edges_action->setEnabled(canRetry);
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
                        peers.append(tr("%1: %2").arg(peer.hostName.isEmpty() ? peer.address : peer.hostName,
                                                      !status.daemonAvailable ? tr("unknown")
                                                      : !peer.enabled         ? tr("disabled")
                                                      : peer.connected
                                                          ? peer.ready && peer.paired ? tr("ready") : tr("connecting")
                                                      : peer.paired ? tr("offline (pairing saved)")
                                                                    : tr("not paired")));
                    }
                    const TrayIconState nextState =
                        (!status.daemonAvailable || !status.flowEnabled)
                            ? TrayIconState::Paused
                            : (ready ? TrayIconState::Connected : TrayIconState::Disconnected);
                    setIconState(nextState);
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
                const TrayIconState nextState =
                    (!status.daemonAvailable || !status.flowEnabled)
                        ? TrayIconState::Paused
                        : ((status.connected && status.ready) ? TrayIconState::Connected : TrayIconState::Disconnected);
                setIconState(nextState);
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

void TrayIcon::setIconState(TrayIconState state) {
    if (state == _icon_state)
        return;
    _icon_state = state;
    _tray->setIcon(trayStatusIcon(state));
}

void TrayIcon::onActivated(QSystemTrayIcon::ActivationReason reason) {
    if (reason == QSystemTrayIcon::Trigger && _window) {
        _show_action->trigger();
    }
}

}
