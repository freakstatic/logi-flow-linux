#include "logi/flow/ui/EdgeDetector.hpp"
#include "logi/flow/ui/FlowWidgets.hpp"
#include "logi/flow/ui/MainWindow.hpp"
#include "logi/flow/ui/PeerPlacement.hpp"
#include "logi/flow/ui/PortalClipboard.hpp"
#include "logi/flow/ui/PortalEdgeDetector.hpp"
#include "logi/flow/ui/TopologyCanvas.hpp"

#include <QHostInfo>
#include <QSettings>
#include <QStringList>
#include <QVector>

namespace logi::flow::ui {

namespace {

constexpr const char* kPeerPlacementSettingKey{"flow/peerPlacement"};

const QString& localHostDisplayName() {
    static const QString cached = [] {
        const QString hostName = QHostInfo::localHostName().trimmed();
        return hostName.isEmpty() ? QStringLiteral("This computer") : hostName;
    }();
    return cached;
}

}

std::optional<int> MainWindow::resolvedPeerPlacementSide() const {
    if (_status_model.status().multiPeer())
        return _peer_placements.side(_status_model.primaryPeer().id);
    return resolvePeerPlacement(_user_peer_placement_side, _peer_placement_direction, _status_model.inferredPeerSide());
}

void MainWindow::syncPeerPlacements() {
    const auto& status = _status_model.status();
    const auto generation = _peer_placements.generation();
    QStringList ids;
    for (const auto& peer : status.peers)
        ids.append(peer.id);
    _peer_placements.retain(ids);
    for (auto it = _loaded_peer_placements.begin(); it != _loaded_peer_placements.end();)
        if (!ids.contains(*it))
            it = _loaded_peer_placements.erase(it);
        else
            ++it;
    QSettings settings;

    if (!_handoff) {
        for (const auto& peer : status.peers) {
            if (peer.horizontalSide && _peer_placements.side(peer.id) != peer.horizontalSide) {
                _peer_placements.assign(peer.id, {});
                const auto occupant = _peer_placements.peerAt(*peer.horizontalSide);
                if (!occupant.isEmpty() && occupant != peer.id) {
                    const auto* other = status.findPeer(occupant);
                    if (!other || !other->horizontalSide)
                        _peer_placements.assign(occupant, {});
                }
            }
        }
        for (const auto& peer : status.peers) {
            if (peer.horizontalSide) {
                _loaded_peer_placements.insert(peer.id);
                _peer_placements.assign(peer.id, peer.horizontalSide);
            }
        }
    }
    for (const auto& peer : status.peers) {
        if ((peer.horizontalSide && !_handoff) || _loaded_peer_placements.contains(peer.id))
            continue;
        _loaded_peer_placements.insert(peer.id);
        const auto key = "flow/peerPlacements/" + QString::fromLatin1(peer.id.toUtf8().toHex());
        auto side = parsePeerPlacement(settings.value(key, "auto").toString());

        if (!settings.contains(key) && status.peers.size() == 1) {
            side = resolvePeerPlacement(_user_peer_placement_side, std::nullopt, _status_model.inferredPeerSide());
            if (!_edge_test_only && side)
                settings.setValue(key, serializePeerPlacement(side));
        }
        if (!_peer_placements.assign(peer.id, side))
            _log_view->append(tr("Saved switching edges conflict; assign a free edge to %1").arg(peer.hostName));
    }
    if (generation != _peer_placements.generation()) {
        _edge_auto.returnGuard = true;
        _auto_resume_timer.start();
        if (_portal_detector->isActive())
            _portal_detector->configureSides(_peer_placements.sides(), _peer_placements.generation());
    }
}

bool MainWindow::applyPeerPlacementFor(const QString& peerId, std::optional<int> side, bool persist) {
    const auto* peer = _status_model.status().findPeer(peerId);
    if (!_status_model.status().multiPeer() || !peer)
        return false;
    _peer_placement_notice.clear();
    if (_handoff && _peer_placements.side(peerId) != side) {
        _peer_placement_notice = tr("Wait for the mouse to return before changing switching edges.");
        _placement_label->setText(_peer_placement_notice);
        setDynamicPropertyIfChanged(_placement_label, "notice", true);
        _placement_label->show();
        return false;
    }
    if (persist && !_edge_test_only && peer->horizontalSide) {
        if (!side || (*side != 0 && *side != 1)) {
            _peer_placement_notice = tr("This shared horizontal layout supports Left and Right.");
            _placement_label->setText(_peer_placement_notice);
            setDynamicPropertyIfChanged(_placement_label, "notice", true);
            _placement_label->show();
            return false;
        }
        sendControlCommand(QString("peer-place peer-id=%1 connection=%2 side=%3\n")
                               .arg(peerId, peer->connection, *side == 0 ? "left" : "right"));
        return true;
    }
    const bool allReadyTwoPeerHorizontal =
        persist && !_edge_test_only && !peer->horizontalSide && side && (*side == 0 || *side == 1) &&
        _status_model.status().peers.size() == 2 &&
        std::ranges::all_of(_status_model.status().peers, [](const auto& p) { return p.switchable(); });
    const auto generation = _peer_placements.generation();
    if (!_peer_placements.assign(peerId, side)) {
        _peer_placement_notice =
            tr("That switching edge is already assigned. Choose another edge; no assignment was changed.");
        _placement_label->setText(_peer_placement_notice);
        setDynamicPropertyIfChanged(_placement_label, "notice", true);
        _placement_label->show();
        _log_view->append(_peer_placement_notice);
        return false;
    }
    if (persist && !_edge_test_only)
        QSettings().setValue("flow/peerPlacements/" + QString::fromLatin1(peerId.toUtf8().toHex()),
                             serializePeerPlacement(side));
    if (allReadyTwoPeerHorizontal)
        sendControlCommand(QString("peer-place peer-id=%1 connection=%2 side=%3\n")
                               .arg(peerId, peer->connection, *side == 0 ? "left" : "right"));
    if (generation != _peer_placements.generation()) {
        _edge_auto.returnGuard = true;
        _auto_resume_timer.start();

        if (_portal_detector->isActive())
            _portal_detector->configureSides(_peer_placements.sides(), _peer_placements.generation());
    }
    updateMultiPeerCards();
    return true;
}

void MainWindow::updateMultiPeerPlacementHint() {
    if (_drag_ghost_label && !_drag_ghost_label->isHidden())
        return;
    const bool hasNotice = !_peer_placement_notice.isEmpty();
    setDynamicPropertyIfChanged(_placement_label, "notice", hasNotice);
    _placement_label->setText(hasNotice ? _peer_placement_notice : QString());
    _placement_label->setVisible(hasNotice);
}

void MainWindow::updateMultiPeerCards() {
    const auto& status = _status_model.status();
    if (!status.multiPeer())
        return;
    _topology_canvas->activateMultiPeerLayout();
    const QVector<QFrame*> frames{_peer_card_frame, _secondary_peer_card_frame};
    const QVector<QLabel*> roles{_topology_canvas->primaryPeerCard().role, _topology_canvas->secondaryPeerCard().role};
    const QVector<QLabel*> titles{_peer_card_title_label, _secondary_peer_card_title_label};
    const QVector<QLabel*> details{_peer_card_detail_label, _secondary_peer_card_detail_label};
    const QVector<QLabel*> states{_peer_card_state_label, _secondary_peer_card_state_label};
    int ready = 0;
    quint64 totalFrames = 0;
    for (auto it = _peer_card_slots.begin(); it != _peer_card_slots.end();)
        if (!status.findPeer(it.key()))
            it = _peer_card_slots.erase(it);
        else
            ++it;
    for (int slot = 0; slot < frames.size(); ++slot) {
        if (!status.findPeer(frames[slot]->property("peerId").toString())) {
            frames[slot]->hide();
            frames[slot]->setProperty("peerId", QVariant());
            _topology_canvas->clearPeerCardVisualState(slot);
        }
    }
    const bool localCursorHere = status.daemonAvailable && status.flowEnabled && status.localMouse.value_or(false);
    const QString remoteCursorPeerId =
        status.daemonAvailable && status.flowEnabled && status.localMouse.has_value() && !*status.localMouse
            ? (_handoff ? _handoff->peerId : status.handoffPeerId)
            : QString();
    for (const auto& peer : status.peers) {
        if (!_peer_card_slots.contains(peer.id))
            _peer_card_slots.insert(peer.id, _peer_card_slots.values().contains(0) ? 1 : 0);
        const auto i = _peer_card_slots.value(peer.id);
        totalFrames += peer.sessionFrames;
        if (peer.switchable())
            ++ready;
        frames[i]->setProperty("peerId", peer.id);
        frames[i]->setAccessibleName(tr("%1 — peer placement and controls").arg(peer.hostName));
        if (roles[i])
            roles[i]->setText(tr("CHANNEL %1").arg(easySwitchChannelText(peer.channel)));
        titles[i]->setText(peer.hostName.isEmpty() ? peer.address.isEmpty() ? peer.id : peer.address : peer.hostName);
        const auto side = _peer_placements.side(peer.id);
        details[i]->setText(
            side ? peer.address
                 : (peer.address.isEmpty() ? tr("Unassigned") : tr("%1 · unassigned").arg(peer.address)));
        const bool peerOnline = status.daemonAvailable && peer.connected && peer.ready;
        const bool peerCursorHere = peerOnline && !remoteCursorPeerId.isEmpty() && peer.id == remoteCursorPeerId;
        states[i]->setText(
            formatPeerStateBadge(status.daemonAvailable, peer.enabled, peer.connected, peer.paired, peer.ready, true));
        states[i]->setToolTip(
            tr("Only this computer's live session facts are shown. "
               "Use the context menu (keyboard Menu/Shift+F10) to choose its edge or controls."));
        applyStyleSheetIfChanged(
            states[i], statusBadgeStyle(peerStateBadgeTone(status.daemonAvailable, peer.enabled, peer.connected,
                                                           peer.paired, peer.ready)));
        _topology_canvas->setPeerCardVisualState(i, side, peerOnline, peerCursorHere);
        int row = 6;
        int col = i * 4;
        if (side) {
            row = *side == EdgeDetector::Top ? 0 : *side == EdgeDetector::Bottom ? 4 : 2;
            col = *side == EdgeDetector::Left ? 0 : *side == EdgeDetector::Right ? 4 : 2;
        }
        auto* frame = frames[i];
        const auto index = _multi_peer_layout->indexOf(frame);
        int oldRow = -1;
        int oldCol = -1;
        int rowSpan = 0;
        int colSpan = 0;
        if (index >= 0)
            _multi_peer_layout->getItemPosition(index, &oldRow, &oldCol, &rowSpan, &colSpan);

        if (oldRow != row || oldCol != col) {
            _multi_peer_layout->addWidget(frame, row, col, Qt::AlignCenter);
            _topology_canvas->update();
        }
        if (frame->isHidden())
            frame->show();
    }
    _connected_label->setText(status.daemonAvailable
                                  ? tr("%1 of %2 computers ready").arg(ready).arg(status.peers.size())
                                  : tr("Peer status unknown · local service unavailable"));
    QString localStateText;
    BadgeTone localTone = BadgeTone::Muted;
    if (!status.daemonAvailable) {
        localStateText = tr("● Offline");
    } else if (!status.flowEnabled) {
        localStateText = tr("● Paused");
        localTone = BadgeTone::Warning;
    } else if (localCursorHere) {
        localStateText = tr("● Active");
        localTone = BadgeTone::Active;
    } else {
        localStateText = tr("● Running");
        localTone = BadgeTone::Active;
    }
    _local_card_state_label->setText(localStateText);
    applyStyleSheetIfChanged(_local_card_state_label, statusBadgeStyle(localTone));
    _topology_canvas->setLocalCardVisualState(localCursorHere);
    _enabled_label->setText(!status.daemonAvailable ? tr("Flow state unknown · waiting for the local service")
                            : status.flowEnabled    ? tr("Flow is on · move off an assigned screen edge to switch")
                                                    : tr("Flow is paused · automatic screen-edge switching is off"));
    if (!_use_clipboard_portal) {
        const auto* target = status.findPeer(_clipboard_peer_id);
        _clipboard_label->setText(!status.daemonAvailable ? tr("Clipboard unavailable")
                                  : target && target->clipboard.pending
                                      ? tr("Clipboard update pending from handoff computer")
                                      : tr("Clipboard follows assigned-edge handoffs"));
    }
    _session_frames_label->setText(status.daemonAvailable ? tr("%1 session frames").arg(totalFrames)
                                                          : tr("Session frames —"));
    _connection_line_left->hide();
    _connection_line_right->hide();
    _advertise_btn->setVisible(status.peers.size() < 2);
    _advertise_btn->setEnabled(!_edge_test_only && status.daemonAvailable && !status.advertising);
    _advertise_btn->setText(status.advertising ? tr("Searching…") : tr("+ Add computer"));
    _advertise_btn->setToolTip(tr("Add another Flow computer without replacing existing pairing"));
    _unpair_btn->hide();
    updateMultiPeerPlacementHint();
}

void MainWindow::applyPeerPlacement(std::optional<int> side, bool persist) {
    if (_status_model.status().multiPeer()) {
        if (persist)
            applyPeerPlacementFor(_status_model.primaryPeer().id, side, true);
        return;
    }
    const int resolvedSide = side.value_or(EdgeDetector::Right);
    if (_portal_detector && _applied_peer_placement_side != resolvedSide)
        pauseAutomaticEdges(tr("Peer edge changed; resume manually"));
    if (persist) {
        _user_peer_placement_side = side;
        if (!_edge_test_only) {
            QSettings settings;
            settings.setValue(kPeerPlacementSettingKey, serializePeerPlacement(side));
        }
    }
    if (_topology_cluster_layout == nullptr || _connection_bridge_layout == nullptr || _peer_card_frame == nullptr ||
        _connection_widget == nullptr || _connection_line_left == nullptr || _connection_line_right == nullptr ||
        _local_card_frame == nullptr) {
        return;
    }

    if (!_applied_peer_placement_side.has_value() || _applied_peer_placement_side.value() != resolvedSide) {
        _topology_canvas->setLegacyDirection(resolvedSide);
        _applied_peer_placement_side = resolvedSide;
    }
}

void MainWindow::loadPeerPlacementPreference() {
    const QSettings settings;
    _user_peer_placement_side = parsePeerPlacement(settings.value(kPeerPlacementSettingKey, "auto").toString());
    applyPeerPlacement(resolvedPeerPlacementSide(), false);
}

void MainWindow::updatePeerDragFeedback(const QPoint& globalPos) {
    if (_topology_canvas)
        _topology_canvas->updateSinglePeerDragPreview(centralWidget(), globalPos);
}

void MainWindow::endPeerDragFeedback() {
    if (_topology_canvas)
        _topology_canvas->endSinglePeerDragPreview();
    applyPeerPlacement(resolvedPeerPlacementSide(), false);
}

void MainWindow::renderEmptyStatus() {
    _connected_label->setText(tr("Waiting for local service status"));
    _flow_channel_label->setText(tr("Local Channel —"));
    _flow_channel_label->setToolTip(QString());
    _advertising_label->setText(tr("Advertising idle"));
    _enabled_label->setText(tr("Flow enable state unknown"));
    _session_frames_label->setText(tr("Frames --"));
    if (!_edge_auto.blocked)
        _edge_label->setText(tr("Edge detection idle"));
    _clipboard_label->setText(tr("Clipboard idle"));
    _peer_card_title_label->setText(tr("No paired peer"));
    _peer_card_detail_label->setText(tr("Start advertising to discover another computer."));
    _peer_card_detail_label->setVisible(true);
    _peer_card_state_label->setText(tr("● Unknown"));
    applyStyleSheetIfChanged(_peer_card_state_label, statusBadgeStyle(BadgeTone::Muted));
    _peer_card_frame->hide();
    _peer_cards_container->hide();
    _connection_widget->hide();
    setDynamicPropertyIfChanged(_placement_label, "notice", false);
    _placement_label->setText(tr("No peer found yet. Start Flow on another computer, then choose Connect."));
    _flow_toggle_btn->setEnabled(false);
    if (_secondary_peer_card_frame != nullptr)
        _secondary_peer_card_frame->hide();
    if (auto* role = _topology_canvas->localCard().role)
        role->setText(tr("THIS COMPUTER"));
    _local_card_title_label->setText(localHostDisplayName());
    _local_card_detail_label->setText(tr("This computer"));
    _local_card_detail_label->setVisible(true);
    _local_card_state_label->setText(tr("● Offline"));
    applyStyleSheetIfChanged(_local_card_state_label, statusBadgeStyle(BadgeTone::Muted));
    _topology_canvas->setLocalCardVisualState(false);
    _topology_canvas->clearPeerCardVisualState(0);
    _topology_canvas->clearPeerCardVisualState(1);
    _connection_line_left->setVisible(false);
    _connection_line_right->setVisible(false);
    _advertise_btn->setVisible(false);
    _advertise_btn->setEnabled(false);
    _unpair_btn->setVisible(false);
    _unpair_btn->setEnabled(false);
}

void MainWindow::renderStatusSummary(const DaemonStatus& status) {
    if (!status.daemonAvailable)
        _connected_label->setText(tr("Peer status unknown · local service unavailable"));
    else if (status.connected && status.ready && status.paired)
        _connected_label->setText(tr("Peer connection established"));
    else if (status.connected && !status.paired)
        _connected_label->setText(tr("Pairing · waiting for peer confirmation"));
    else if (status.connected)
        _connected_label->setText(tr("Setting up the connection"));
    else if (status.advertising && status.pairing)
        _connected_label->setText(tr("Looking for a peer to pair with…"));
    else if (status.paired)
        _connected_label->setText(tr("Peer offline · pairing saved"));
    else
        _connected_label->setText(tr("Connect another computer"));

    _flow_channel_label->setText(tr("Local Channel %1").arg(easySwitchChannelText(status.localChannel, "—")));
    _flow_channel_label->setToolTip(tr("Flow protocol channel: %1").arg(channelText(status.localChannel, "—")));
    _advertising_label->setText(status.advertising
                                    ? tr("Discoverable · %1s remaining").arg(status.advertiseRemaining.count() / 1000)
                                    : tr("Discovery idle"));

    if (_pending_enabled_state.has_value() && status.flowEnabled == _pending_enabled_state.value() &&
        (!_pending_enabled_state.value() || !_edge_auto.flowEnableInFlight))
        _pending_enabled_state.reset();
    const bool displayedEnabled = _pending_enabled_state.value_or(status.flowEnabled);
    _enabled_label->setText(status.flowEnabled
                                ? tr("Flow is on · screen edges follow desktop approval and mouse readiness")
                                : tr("Flow is off · automatic screen-edge switching is paused"));
    if (status.daemonAvailable && status.flowEnabled && status.connected && !status.paired) {
        _enabled_label->setText(tr("Flow is on · pairing may take over a minute while the peer confirms settings"));
        _advertising_label->setText(tr("Pairing in progress"));
    }
    _flow_toggle_btn->blockSignals(true);
    _flow_toggle_btn->setChecked(displayedEnabled);
    _flow_toggle_btn->blockSignals(false);
    _flow_toggle_btn->setEnabled(!_edge_test_only && !_pending_enabled_state.has_value());
    if (!status.daemonAvailable) {
        _enabled_label->setText(tr("Flow state unknown · waiting for the local service"));
        _flow_toggle_btn->setEnabled(false);
        _advertising_label->setText(tr("Discovery status unknown"));
    }

    _session_frames_label->setText(status.daemonAvailable ? tr("%1 session frames").arg(status.sessionFrames)
                                                          : tr("Session frames —"));

    if (_use_clipboard_portal)
        _clipboard_label->setText(_portal_clipboard->status());
    else if (!status.daemonAvailable)
        _clipboard_label->setText(tr("Clipboard unavailable"));
    else if (status.clipboard.pending && status.clipboard.format == "file")
        _clipboard_label->setText(tr("Receiving files…"));
    else if (status.clipboard.pending)
        _clipboard_label->setText(tr("Clipboard update pending"));
    else
        _clipboard_label->setText(status.connected && status.ready ? tr("Clipboard ready") : tr("Clipboard idle"));

    if (auto* role = _topology_canvas->localCard().role)
        role->setText(tr("CHANNEL %1").arg(easySwitchChannelText(status.localChannel, "—")));
    _local_card_title_label->setText(localHostDisplayName());
    _local_card_detail_label->setText(tr("This computer"));
    _local_card_detail_label->setVisible(true);
}

void MainWindow::renderSinglePeerCards(const DaemonStatus& status, const PeerTopology& topology) {
    const auto& peer = _status_model.primaryPeer();
    const bool hasPrimaryPeer = peer.hasIdentity();
    QString peerCardTitle = peer.hostName;
    if (peerCardTitle.isEmpty() || peerCardTitle == "—")
        peerCardTitle = !peer.address.isEmpty() ? peer.address : tr("No paired peer");

    const bool localCursorHere = status.daemonAvailable && status.flowEnabled && status.localMouse.value_or(false);
    QString localStateText;
    BadgeTone localTone = BadgeTone::Muted;
    if (!status.daemonAvailable) {
        localStateText = tr("● Offline");
    } else if (!status.flowEnabled) {
        localStateText = tr("● Paused");
        localTone = BadgeTone::Warning;
    } else if (localCursorHere) {
        localStateText = tr("● Active");
        localTone = BadgeTone::Active;
    } else {
        localStateText = tr("● Running");
        localTone = BadgeTone::Active;
    }
    _local_card_state_label->setText(localStateText);
    applyStyleSheetIfChanged(_local_card_state_label, statusBadgeStyle(localTone));
    _topology_canvas->setLocalCardVisualState(localCursorHere);

    if (auto* role = _topology_canvas->primaryPeerCard().role)
        role->setText(hasPrimaryPeer ? tr("CHANNEL %1").arg(easySwitchChannelText(peer.channel)) : tr("FLOW PEER"));
    _peer_card_title_label->setText(peerCardTitle);
    if (!hasPrimaryPeer)
        _peer_card_detail_label->setText(tr("Enable Flow on another computer, then choose Connect."));
    else if (!peer.address.isEmpty() && peerCardTitle != peer.address)
        _peer_card_detail_label->setText(peer.address);
    else
        _peer_card_detail_label->clear();
    _peer_card_detail_label->setVisible(true);

    const bool primaryConnected = topology.primary && topology.primary->connected;
    const bool primaryOnline = status.daemonAvailable && primaryConnected;
    _peer_card_state_label->setText(formatPeerStateBadge(status.daemonAvailable, peer.enabled, primaryConnected,
                                                         status.paired, status.ready, hasPrimaryPeer));
    applyStyleSheetIfChanged(_peer_card_state_label,
                             statusBadgeStyle(peerStateBadgeTone(status.daemonAvailable, peer.enabled, primaryConnected,
                                                                 status.paired, status.ready)));
    _topology_canvas->setPeerCardVisualState(0, std::nullopt, primaryOnline, false);
    const QString offlineExplanation =
        tr("Offline means no active Flow connection. Saved pairing does not indicate availability or power state.");
    if (!status.daemonAvailable)
        _peer_card_state_label->setToolTip(
            tr("The local service is unavailable; this computer's connection status cannot be checked."));
    else if (primaryConnected && !status.paired)
        _peer_card_state_label->setToolTip(
            tr("The tunnel is open, but peer Settings are not confirmed. Pairing may take over a minute."));
    else if (primaryConnected)
        _peer_card_state_label->setToolTip(
            tr("The Flow tunnel is open; the connection summary shows whether setup is complete."));
    else
        _peer_card_state_label->setToolTip(offlineExplanation);

    const auto& secondaryPeer = topology.secondary;
    if (_secondary_peer_card_frame != nullptr) {
        if (secondaryPeer.has_value()) {
            if (auto* role = _topology_canvas->secondaryPeerCard().role)
                role->setText(tr("CHANNEL %1").arg(easySwitchChannelText(secondaryPeer->channel)));
            const QString secondaryTitle =
                !secondaryPeer->hostName.isEmpty() ? secondaryPeer->hostName : secondaryPeer->address;
            _secondary_peer_card_title_label->setText(secondaryTitle);
            if (!secondaryPeer->address.isEmpty() && secondaryTitle != secondaryPeer->address)
                _secondary_peer_card_detail_label->setText(secondaryPeer->address);
            else
                _secondary_peer_card_detail_label->clear();
            _secondary_peer_card_detail_label->setVisible(true);
            _secondary_peer_card_state_label->setText(formatPeerStateBadge(
                status.daemonAvailable, secondaryPeer->enabled, secondaryPeer->connected, true, true, true));
            applyStyleSheetIfChanged(_secondary_peer_card_state_label,
                                     statusBadgeStyle(peerStateBadgeTone(status.daemonAvailable, secondaryPeer->enabled,
                                                                         secondaryPeer->connected, true, true)));
            _topology_canvas->setPeerCardVisualState(1, std::nullopt,
                                                     status.daemonAvailable && secondaryPeer->connected, false);
            _secondary_peer_card_state_label->setToolTip(!status.daemonAvailable ? _peer_card_state_label->toolTip()
                                                         : secondaryPeer->connected
                                                             ? tr("This peer has an active Flow connection.")
                                                             : offlineExplanation);
            _secondary_peer_card_frame->show();
        } else {
            _secondary_peer_card_frame->hide();
            _topology_canvas->clearPeerCardVisualState(1);
        }
    }

    _connection_line_left->setVisible(topology.showBridge);
    _connection_line_right->setVisible(topology.showBridge);
    _advertise_btn->setVisible(!status.paired);
    _advertise_btn->setEnabled(status.daemonAvailable && !status.advertising);
    _advertise_btn->setText(status.advertising ? tr("Searching…") : tr("Connect"));
    _advertise_btn->setToolTip(status.advertising
                                   ? tr("Searching for a Flow peer and starting pairing")
                                   : tr("Discover and pair, or reconnect without clearing saved pairing"));
    _unpair_btn->setVisible(status.paired);
    _unpair_btn->setEnabled(status.daemonAvailable && status.paired);
    applyPeerPlacement(resolvedPeerPlacementSide(), false);

    if (!hasPrimaryPeer) {
        _placement_label->setText(status.advertising && status.pairing
                                      ? tr("Searching for another computer…")
                                      : tr("No peer found. Choose Connect to search."));
        _placement_label->show();
    } else if (status.protocolVersion >= 2 || status.peers.size() > 1) {
        _placement_label->setText(
            tr("This service does not advertise multi-peer targeting. "
               "Automatic switching and clipboard routing are unavailable."));
        _placement_label->show();
        _unpair_btn->setEnabled(false);
    } else {
        _placement_label->clear();
        _placement_label->hide();
    }
}

void MainWindow::updateStatusDisplay() {
    if (!_status_model.status().multiPeer())
        _topology_canvas->restoreLegacyLayout();
    if (!_status_model.hasStatus()) {
        renderEmptyStatus();
        return;
    }

    const auto& status = _status_model.status();
    const auto& topology = _status_model.topology();
    const bool hasPrimaryPeer = _status_model.primaryPeer().hasIdentity();
    const bool hasSecondaryPeer = topology.secondary && topology.secondary->hasIdentity();
    if (!status.multiPeer()) {
        _peer_card_frame->setVisible(hasPrimaryPeer);
        _peer_cards_container->setVisible(hasPrimaryPeer || hasSecondaryPeer);
        _connection_widget->show();
    }
    renderStatusSummary(status);
    if (status.multiPeer()) {
        updateMultiPeerCards();
        return;
    }
    renderSinglePeerCards(status, topology);
}

}
