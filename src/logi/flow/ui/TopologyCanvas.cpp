// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/ui/TopologyCanvas.hpp"

#include "logi/flow/ui/EdgeDetector.hpp"
#include "logi/flow/ui/FlowWidgets.hpp"
#include "logi/flow/ui/PeerPlacement.hpp"

#include <QHBoxLayout>
#include <QStyle>
#include <QVBoxLayout>

namespace logi::flow::ui {

TopologyCanvas::HostCardWidgets TopologyCanvas::makeHostCard(const QString& accentObjectName, bool draggable) {
    auto* card = draggable ? static_cast<QFrame*>(new DraggableHostCard) : new QFrame;
    card->setObjectName(accentObjectName);
    card->setMinimumSize(200, 156);
    card->setMaximumWidth(340);
    card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    auto* cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(14, 12, 14, 16);
    cardLayout->setSpacing(8);

    auto* role = new QLabel(accentObjectName == "hostCardAccent" ? tr("THIS COMPUTER")
                            : draggable                          ? tr("FLOW PEER")
                                                                 : tr("SAVED PEER"));
    role->setObjectName("hostCardRole");
    role->setAlignment(Qt::AlignCenter);

    auto* title = new QLabel;
    title->setObjectName("hostCardTitle");
    title->setAlignment(Qt::AlignCenter);
    title->setWordWrap(true);
    title->setTextFormat(Qt::PlainText);
    title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto* detail = new QLabel;
    detail->setObjectName("hostCardDetail");
    detail->setAlignment(Qt::AlignCenter);
    detail->setWordWrap(true);
    detail->setTextFormat(Qt::PlainText);

    auto* state = new QLabel;
    state->setObjectName("hostCardState");
    state->setAlignment(Qt::AlignCenter);

    if (draggable) {
        for (auto* label : {role, title, detail, state})
            label->setAttribute(Qt::WA_TransparentForMouseEvents);
    }

    cardLayout->addStretch();
    cardLayout->addWidget(role);
    cardLayout->addWidget(title);
    cardLayout->addWidget(detail);
    cardLayout->addWidget(state, 0, Qt::AlignHCenter);
    cardLayout->addStretch();

    return {card, title, detail, state};
}

TopologyCanvas::TopologyCanvas(QWidget* parent) : QFrame(parent) {
    setObjectName("flowCanvas");
    auto* flowCanvasLayout = new QVBoxLayout(this);
    flowCanvasLayout->setContentsMargins(20, 18, 20, 18);
    flowCanvasLayout->setSpacing(14);

    auto* flowHeading = new QLabel(tr("Your computers"));
    flowHeading->setObjectName("sectionTitle");
    flowCanvasLayout->addWidget(flowHeading, 0, Qt::AlignLeft);

    _placement_label = new QLabel(tr("Drag the peer card to choose a switching edge."));
    _placement_label->setObjectName("metricMeta");
    _placement_label->setWordWrap(true);
    flowCanvasLayout->addWidget(_placement_label);

    auto* hostRow = new QHBoxLayout;
    hostRow->setSpacing(22);

    _primary_peer_card = makeHostCard("peerCardMuted", true);
    _secondary_peer_card = makeHostCard("peerCardMuted", true);
    _secondary_peer_card.frame->hide();

    for (auto* frame : {_primary_peer_card.frame, _secondary_peer_card.frame}) {
        auto* card = static_cast<DraggableHostCard*>(frame);
        card->setToolTip(tr("Drag around This computer to choose the Flow trigger edge"));
        card->setFocusPolicy(Qt::StrongFocus);
        card->setAccessibleName(tr("Peer placement and controls"));
        card->setContextMenuPolicy(Qt::CustomContextMenu);
    }

    _peer_cards_container = new QFrame;
    _peer_cards_container->setMaximumWidth(340);
    _peer_cards_layout = new QBoxLayout(QBoxLayout::TopToBottom);
    _peer_cards_layout->setContentsMargins(0, 0, 0, 0);
    _peer_cards_layout->setSpacing(18);
    _peer_cards_container->setLayout(_peer_cards_layout);
    _peer_cards_layout->addWidget(_primary_peer_card.frame);
    _peer_cards_layout->addWidget(_secondary_peer_card.frame);

    _connection_widget = new QFrame;
    _connection_widget->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    auto* connectionColumn = new QVBoxLayout(_connection_widget);
    connectionColumn->setSpacing(8);
    connectionColumn->setAlignment(Qt::AlignCenter);

    _connection_bridge_layout = new QBoxLayout(QBoxLayout::LeftToRight);
    _connection_bridge_layout->setContentsMargins(0, 0, 0, 0);
    _connection_bridge_layout->setSpacing(8);

    _connection_line_left = new QFrame;
    _connection_line_left->setObjectName("connectionLine");
    _connection_line_left->setFixedWidth(18);
    _connection_line_left->setFixedHeight(2);
    _connection_bridge_layout->addWidget(_connection_line_left, 0, Qt::AlignVCenter);

    _advertise_btn = new QPushButton(tr("Connect"));
    _advertise_btn->setObjectName("connectionButton");
    _advertise_btn->setToolTip(tr("Scan and connect to a peer"));
    _advertise_btn->setFixedHeight(36);
    _connection_bridge_layout->addWidget(_advertise_btn, 0, Qt::AlignCenter);

    _unpair_btn = new QPushButton;
    _unpair_btn->setObjectName("disconnectButton");
    _unpair_btn->setText(tr("Unpair"));
    _unpair_btn->setAccessibleName(tr("Remove peer pairing"));
    _unpair_btn->setToolTip(tr("Remove pairing"));
    _unpair_btn->setMinimumSize(76, 36);
    _unpair_btn->setVisible(false);
    _unpair_btn->setEnabled(false);
    _connection_bridge_layout->addWidget(_unpair_btn, 0, Qt::AlignCenter);

    _connection_line_right = new QFrame;
    _connection_line_right->setObjectName("connectionLine");
    _connection_line_right->setFixedWidth(18);
    _connection_line_right->setFixedHeight(2);
    _connection_bridge_layout->addWidget(_connection_line_right, 0, Qt::AlignVCenter);
    connectionColumn->addLayout(_connection_bridge_layout);

    _local_card = makeHostCard("hostCardAccent", false);

    _topology_cluster_layout = new QBoxLayout(QBoxLayout::LeftToRight);
    _topology_cluster_layout->setContentsMargins(0, 0, 0, 0);
    _topology_cluster_layout->setSpacing(22);
    _topology_cluster_layout->addWidget(_peer_cards_container, 1);
    _topology_cluster_layout->addWidget(_connection_widget);
    _topology_cluster_layout->addWidget(_local_card.frame, 1);
    hostRow->addLayout(_topology_cluster_layout, 1);

    _multi_peer_layout = new QGridLayout;
    _multi_peer_layout->setSpacing(12);
    hostRow->addLayout(_multi_peer_layout, 1);

    flowCanvasLayout->addLayout(hostRow);
}

void TopologyCanvas::activateMultiPeerLayout() {
    if (_multi_peer_layout_active)
        return;
    _multi_peer_layout_active = true;
    _peer_cards_container->hide();
    _multi_peer_layout->addWidget(_local_card.frame, 2, 2, Qt::AlignCenter);
    _multi_peer_layout->addWidget(_connection_widget, 7, 0, 1, 5, Qt::AlignCenter);
}

void TopologyCanvas::restoreLegacyLayout() {
    if (!_multi_peer_layout_active)
        return;
    _multi_peer_layout_active = false;
    _peer_cards_layout->addWidget(_primary_peer_card.frame);
    _peer_cards_layout->addWidget(_secondary_peer_card.frame);
    _topology_cluster_layout->addWidget(_peer_cards_container, 1);
    _topology_cluster_layout->addWidget(_connection_widget);
    _topology_cluster_layout->addWidget(_local_card.frame, 1);
}

void TopologyCanvas::setLegacyDirection(int resolvedSide) {
    QBoxLayout::Direction direction = QBoxLayout::RightToLeft;
    bool horizontal = true;
    switch (resolvedSide) {
        case EdgeDetector::Left:
            direction = QBoxLayout::LeftToRight;
            break;
        case EdgeDetector::Right:
            direction = QBoxLayout::RightToLeft;
            break;
        case EdgeDetector::Top:
            direction = QBoxLayout::TopToBottom;
            horizontal = false;
            break;
        case EdgeDetector::Bottom:
            direction = QBoxLayout::BottomToTop;
            horizontal = false;
            break;
        default:
            return;
    }
    _topology_cluster_layout->setDirection(direction);
    _connection_bridge_layout->setDirection(direction);
    const int width = horizontal ? 18 : 2;
    const int height = horizontal ? 2 : 18;
    for (auto* line : {_connection_line_left, _connection_line_right}) {
        line->setFixedWidth(width);
        line->setFixedHeight(height);
    }
}

QLabel* TopologyCanvas::showMultiPeerDragGhost(QWidget* overlayParent, DraggableHostCard* card, const QString& hostName,
                                               const QPoint& dropPos, const QPoint& grabOffset,
                                               std::optional<int> dropSide) {
    if (!overlayParent || !card || !_local_card.frame)
        return _drag_ghost_label;
    if (!_drag_ghost_label) {
        _drag_ghost_label = new QLabel(overlayParent);
        _drag_ghost_label->setAlignment(Qt::AlignCenter);
        _drag_ghost_label->setWordWrap(true);
        _drag_ghost_label->setTextFormat(Qt::PlainText);
        _drag_ghost_label->setAttribute(Qt::WA_TransparentForMouseEvents);
        _drag_ghost_label->setStyleSheet(
            "background:#173731; color:#effaf6; border:2px solid #2ad7cd; border-radius:10px;");
    }
    _drag_ghost_label->setText(hostName);
    _drag_ghost_label->resize(card->size());
    const QRect local(overlayParent->mapFromGlobal(_local_card.frame->mapToGlobal(QPoint())),
                      _local_card.frame->size());
    const auto placement = peerDragPlacement(local, card->size(), overlayParent->mapFromGlobal(dropPos) - grabOffset,
                                             dropSide.value_or(EdgeDetector::Right));
    _drag_ghost_label->move(placement.topLeft);
    _drag_ghost_label->show();
    _drag_ghost_label->raise();
    _placement_label->setText(tr("Release to assign %1 edge").arg(serializePeerPlacement(dropSide)));
    return _drag_ghost_label;
}

void TopologyCanvas::hideMultiPeerDragGhost() {
    if (_drag_ghost_label)
        _drag_ghost_label->hide();
}

void TopologyCanvas::updateSinglePeerDragPreview(QWidget* overlayParent, const QPoint& globalPos) {
    if (!overlayParent || !_primary_peer_card.frame || !_local_card.frame || !_peer_cards_layout)
        return;
    auto* peerFrame = _primary_peer_card.frame;
    if (!_drag_preview_active) {
        _drag_preview_active = true;
        _drag_grab_offset = globalPos - peerFrame->mapToGlobal(QPoint(0, 0));
        if (!_peer_card_placeholder) {
            _peer_card_placeholder = new QFrame(overlayParent);
            _peer_card_placeholder->setFixedSize(peerFrame->size());
        }
        _peer_card_placeholder->setVisible(true);
        _peer_card_placeholder->setFixedSize(peerFrame->size());
        _peer_cards_layout->insertWidget(0, _peer_card_placeholder);
        _peer_cards_layout->removeWidget(peerFrame);
        peerFrame->setParent(overlayParent);
        peerFrame->show();
        peerFrame->raise();
        peerFrame->setProperty("dragging", true);
        peerFrame->style()->unpolish(peerFrame);
        peerFrame->style()->polish(peerFrame);
    }

    const QRect localRect(overlayParent->mapFromGlobal(_local_card.frame->mapToGlobal(QPoint(0, 0))),
                          _local_card.frame->size());
    const QPoint freePos = overlayParent->mapFromGlobal(globalPos) - _drag_grab_offset;
    const auto fallbackSide =
        placementSideFromPoint(globalPos, _local_card.frame->mapToGlobal(_local_card.frame->rect().center()));
    const auto placement = peerDragPlacement(localRect, peerFrame->size(), freePos, fallbackSide);
    peerFrame->move(placement.topLeft);
}

bool TopologyCanvas::endSinglePeerDragPreview() {
    if (!_drag_preview_active)
        return false;
    _drag_preview_active = false;
    if (_primary_peer_card.frame) {
        _primary_peer_card.frame->setProperty("dragging", false);
        _primary_peer_card.frame->style()->unpolish(_primary_peer_card.frame);
        _primary_peer_card.frame->style()->polish(_primary_peer_card.frame);
        _primary_peer_card.frame->update();
    }
    if (_peer_card_placeholder) {
        _peer_cards_layout->removeWidget(_peer_card_placeholder);
        _peer_card_placeholder->hide();
    }
    if (_primary_peer_card.frame && _peer_cards_layout)
        _peer_cards_layout->insertWidget(0, _primary_peer_card.frame);
    return true;
}

void TopologyCanvas::clearDragCallbacks() {
    for (auto* card : {_primary_peer_card.frame, _secondary_peer_card.frame}) {
        if (card)
            static_cast<DraggableHostCard*>(card)->setEndCallback({});
    }
}

}  // namespace logi::flow::ui
