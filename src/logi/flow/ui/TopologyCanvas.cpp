#include "logi/flow/ui/TopologyCanvas.hpp"

#include "logi/flow/ui/EdgeDetector.hpp"
#include "logi/flow/ui/FlowWidgets.hpp"
#include "logi/flow/ui/PeerPlacement.hpp"

#include <QHBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>

namespace logi::flow::ui {

TopologyCanvas::HostCardWidgets TopologyCanvas::makeHostCard(const QString& accentObjectName, bool draggable) {
    auto* card = draggable ? static_cast<QFrame*>(new DraggableHostCard) : new QFrame;
    card->setObjectName(accentObjectName);
    card->setMinimumSize(204, 164);
    card->setMaximumSize(204, 164);
    card->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    auto* cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(14, 10, 10, 14);
    cardLayout->setSpacing(6);

    const bool isLocal = accentObjectName == "hostCardAccent";
    auto* role = new QLabel(isLocal ? tr("THIS COMPUTER") : draggable ? tr("FLOW PEER") : tr("SAVED PEER"));
    role->setObjectName("hostCardRole");
    role->setAlignment(Qt::AlignCenter);

    auto* icon = new QLabel;
    icon->setObjectName("hostCardIcon");
    icon->setAlignment(Qt::AlignCenter);
    icon->setFixedHeight(22);
    icon->setPixmap(monitorGlyphPixmap(isLocal ? QColor("#e2e5ec") : QColor("#b8beca")));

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

    auto* headerRow = new QHBoxLayout;
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(0);
    headerRow->addSpacing(24);
    headerRow->addStretch();
    headerRow->addWidget(role, 0, Qt::AlignVCenter);
    headerRow->addStretch();

    QPushButton* menuButton = nullptr;
    if (draggable) {
        menuButton = new QPushButton(QStringLiteral("⋮"));
        menuButton->setObjectName("cardMenuButton");
        menuButton->setFixedSize(24, 24);
        menuButton->setCursor(Qt::PointingHandCursor);
        menuButton->setAccessibleName(tr("Computer actions"));
        menuButton->setToolTip(tr("Switching edge, enable/disable, or remove"));
        headerRow->addWidget(menuButton, 0, Qt::AlignRight | Qt::AlignTop);
    } else {
        headerRow->addSpacing(24);
    }
    cardLayout->addLayout(headerRow);

    if (draggable) {
        for (auto* label : {role, icon, title, detail, state})
            label->setAttribute(Qt::WA_TransparentForMouseEvents);
    }

    cardLayout->addWidget(icon, 0, Qt::AlignHCenter);
    cardLayout->addWidget(title);
    cardLayout->addWidget(detail);
    cardLayout->addStretch(1);
    cardLayout->addWidget(state, 0, Qt::AlignHCenter);

    return {card, role, icon, title, detail, state, menuButton};
}

TopologyCanvas::TopologyCanvas(QWidget* parent) : QFrame(parent) {
    setObjectName("flowCanvas");
    auto* flowCanvasLayout = new QVBoxLayout(this);
    flowCanvasLayout->setContentsMargins(22, 22, 22, 22);
    flowCanvasLayout->setSpacing(0);

    _placement_label = new QLabel(tr("Drag the peer card to choose a switching edge."));
    _placement_label->setObjectName("metricMeta");
    _placement_label->setWordWrap(true);

    flowCanvasLayout->addStretch(1);

    _host_row_layout = new QHBoxLayout;
    _host_row_layout->setSpacing(0);

    _primary_peer_card = makeHostCard("peerCardMuted", true);
    _secondary_peer_card = makeHostCard("peerCardMuted", true);
    _secondary_peer_card.frame->hide();

    for (auto* card : {_primary_peer_card.frame, _secondary_peer_card.frame}) {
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
    _host_row_layout->addLayout(_topology_cluster_layout, 1);

    _multi_peer_layout = new QGridLayout;
    _multi_peer_layout->setContentsMargins(0, 0, 0, 0);
    _multi_peer_layout->setHorizontalSpacing(6);
    _multi_peer_layout->setVerticalSpacing(6);
    auto* multiPeerRow = new QHBoxLayout;
    multiPeerRow->setContentsMargins(0, 0, 0, 0);
    multiPeerRow->setSpacing(0);
    multiPeerRow->addStretch(1);
    multiPeerRow->addLayout(_multi_peer_layout, 0);
    multiPeerRow->addStretch(1);
    _host_row_layout->addLayout(multiPeerRow, 0);

    flowCanvasLayout->addLayout(_host_row_layout);
    flowCanvasLayout->addStretch(1);
}

void TopologyCanvas::activateMultiPeerLayout() {
    if (_multi_peer_layout_active)
        return;
    _multi_peer_layout_active = true;
    _peer_cards_container->hide();
    _connection_widget->hide();
    if (_host_row_layout) {
        _host_row_layout->setStretch(0, 0);
        _host_row_layout->setStretch(1, 1);
    }
    if (_header_actions_layout)
        _header_actions_layout->addWidget(_advertise_btn, 0, Qt::AlignVCenter);
    _multi_peer_layout->addWidget(_local_card.frame, 2, 2, Qt::AlignCenter);
    refreshConnectorSpacing();
    update();
}

void TopologyCanvas::restoreLegacyLayout() {
    if (!_multi_peer_layout_active)
        return;
    _multi_peer_layout_active = false;
    _peer_connectors = {};
    if (_host_row_layout) {
        _host_row_layout->setStretch(0, 1);
        _host_row_layout->setStretch(1, 0);
    }
    _peer_cards_layout->addWidget(_primary_peer_card.frame);
    _peer_cards_layout->addWidget(_secondary_peer_card.frame);
    _connection_bridge_layout->insertWidget(1, _advertise_btn, 0, Qt::AlignCenter);
    _topology_cluster_layout->addWidget(_peer_cards_container, 1);
    _topology_cluster_layout->addWidget(_connection_widget);
    _topology_cluster_layout->addWidget(_local_card.frame, 1);
    refreshConnectorSpacing();
    update();
}

void TopologyCanvas::setLocalCardVisualState(bool cursorHere) const {
    setDynamicPropertyIfChanged(_local_card.frame, "cursorHere", cursorHere);
    if (_local_card.icon)
        _local_card.icon->setPixmap(monitorGlyphPixmap(cursorHere ? QColor("#ffffff") : QColor("#e2e5ec")));
}

void TopologyCanvas::setPeerCardVisualState(int slot, std::optional<int> side, bool online, bool cursorHere) {
    if (slot < 0 || slot > 1)
        return;
    const auto& card = slot == 0 ? _primary_peer_card : _secondary_peer_card;
    setDynamicPropertyIfChanged(card.frame, "online", online);
    setDynamicPropertyIfChanged(card.frame, "cursorHere", cursorHere);
    if (card.icon) {
        const QColor glyphColor = cursorHere ? QColor("#ffffff") : online ? QColor("#b8beca") : QColor("#5c606b");
        card.icon->setPixmap(monitorGlyphPixmap(glyphColor));
    }
    const PeerConnectorState next{side, online, true};
    auto& current = _peer_connectors[slot];
    if (current.side != next.side || current.online != next.online || current.visible != next.visible) {
        current = next;
        refreshConnectorSpacing();
        update();
    }
}

void TopologyCanvas::clearPeerCardVisualState(int slot) {
    if (slot < 0 || slot > 1)
        return;
    auto& current = _peer_connectors[slot];
    if (current.visible || current.side.has_value()) {
        current = {};
        refreshConnectorSpacing();
        update();
    }
}

void TopologyCanvas::refreshConnectorSpacing() {
    if (!_multi_peer_layout)
        return;
    const int cardWidth = _multi_peer_layout_active ? 204 : 0;
    const int cardHeight = _multi_peer_layout_active ? 164 : 0;
    const int horizontalBridge = _multi_peer_layout_active ? 40 : 0;
    const int verticalBridge = _multi_peer_layout_active ? 28 : 0;
    _multi_peer_layout->setColumnMinimumWidth(0, cardWidth);
    _multi_peer_layout->setColumnMinimumWidth(1, horizontalBridge);
    _multi_peer_layout->setColumnMinimumWidth(2, cardWidth);
    _multi_peer_layout->setColumnMinimumWidth(3, horizontalBridge);
    _multi_peer_layout->setColumnMinimumWidth(4, cardWidth);
    _multi_peer_layout->setRowMinimumHeight(0, cardHeight);
    _multi_peer_layout->setRowMinimumHeight(1, verticalBridge);
    _multi_peer_layout->setRowMinimumHeight(2, cardHeight);
    _multi_peer_layout->setRowMinimumHeight(3, verticalBridge);
    _multi_peer_layout->setRowMinimumHeight(4, cardHeight);
}

QRect TopologyCanvas::sideSlotRect(int side, const QSize& size) const {
    constexpr std::array<std::pair<int, int>, 4> cells{{{2, 0}, {2, 4}, {0, 2}, {4, 2}}};
    const auto [row, column] = cells[side];
    const QRect cell = _multi_peer_layout->cellRect(row, column);
    if (cell.width() < size.width() || cell.height() < size.height())
        return {};
    return QRect(cell.topLeft() + QPoint((cell.width() - size.width()) / 2, (cell.height() - size.height()) / 2), size);
}

void TopologyCanvas::paintEvent(QPaintEvent* event) {
    QFrame::paintEvent(event);
    if (!_multi_peer_layout_active || !_local_card.frame || !_local_card.frame->isVisible())
        return;

    const QRect localRect(_local_card.frame->mapTo(this, QPoint(0, 0)), _local_card.frame->size());
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    if (!_drag_ghost_label || _drag_ghost_label->isHidden()) {
        const std::array<QString, 4> names{tr("Left"), tr("Right"), tr("Top"), tr("Bottom")};
        for (int side = 0; side < static_cast<int>(names.size()); ++side) {
            if (std::ranges::any_of(_peer_connectors,
                                    [side](const auto& peer) { return peer.visible && peer.side == side; }))
                continue;
            const auto slot = sideSlotRect(side, _local_card.frame->size());
            if (!slot.isValid())
                continue;
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(QColor("#3d404a"), 1.0, Qt::DashLine));
            painter.drawRoundedRect(QRectF(slot).adjusted(0.5, 0.5, -0.5, -0.5), 12, 12);
            painter.setPen(QColor("#8f96a6"));
            painter.drawText(slot, Qt::AlignCenter, names[side]);
        }
    }

    for (int slot = 0; slot < 2; ++slot) {
        const auto& connector = _peer_connectors[slot];
        const auto* peerFrame = slot == 0 ? _primary_peer_card.frame : _secondary_peer_card.frame;
        if (!connector.visible || !connector.side || !peerFrame || !peerFrame->isVisible())
            continue;
        const QRect peerRect(peerFrame->mapTo(this, QPoint(0, 0)), peerFrame->size());
        QPointF start;
        QPointF end;
        bool horizontal = true;
        constexpr qreal inset{6.0};
        switch (*connector.side) {
            case EdgeDetector::Left:
                start = QPointF(peerRect.right() + 1 + inset, localRect.center().y());
                end = QPointF(localRect.left() - inset, localRect.center().y());
                break;
            case EdgeDetector::Right:
                start = QPointF(localRect.right() + 1 + inset, localRect.center().y());
                end = QPointF(peerRect.left() - inset, localRect.center().y());
                break;
            case EdgeDetector::Top:
                horizontal = false;
                start = QPointF(localRect.center().x(), peerRect.bottom() + 1 + inset);
                end = QPointF(localRect.center().x(), localRect.top() - inset);
                break;
            case EdgeDetector::Bottom:
                horizontal = false;
                start = QPointF(localRect.center().x(), localRect.bottom() + 1 + inset);
                end = QPointF(localRect.center().x(), peerRect.top() - inset);
                break;
            default:
                continue;
        }
        if ((horizontal && end.x() <= start.x() + 6.0) || (!horizontal && end.y() <= start.y() + 6.0))
            continue;

        const QPointF mid((start.x() + end.x()) / 2.0, (start.y() + end.y()) / 2.0);
        const qreal span = horizontal ? (end.x() - start.x()) : (end.y() - start.y());
        if (connector.online) {
            QPen linePen(QColor("#2ea895"), 1.6, Qt::SolidLine, Qt::RoundCap);
            painter.setPen(linePen);
            if (span >= 24.0) {
                if (horizontal) {
                    painter.drawLine(start, QPointF(mid.x() - 9.0, mid.y()));
                    painter.drawLine(QPointF(mid.x() + 9.0, mid.y()), end);
                } else {
                    painter.drawLine(start, QPointF(mid.x(), mid.y() - 9.0));
                    painter.drawLine(QPointF(mid.x(), mid.y() + 9.0), end);
                }
                QPen chevronPen(QColor("#4fd2ff"), 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
                painter.setPen(chevronPen);
                if (horizontal) {
                    const QPointF leftArrow[]{
                        {mid.x() - 2.0, mid.y() - 3.5}, {mid.x() - 5.5, mid.y()}, {mid.x() - 2.0, mid.y() + 3.5}};
                    const QPointF rightArrow[]{
                        {mid.x() + 2.0, mid.y() - 3.5}, {mid.x() + 5.5, mid.y()}, {mid.x() + 2.0, mid.y() + 3.5}};
                    painter.drawPolyline(leftArrow, 3);
                    painter.drawPolyline(rightArrow, 3);
                } else {
                    const QPointF upArrow[]{
                        {mid.x() - 3.5, mid.y() - 2.0}, {mid.x(), mid.y() - 5.5}, {mid.x() + 3.5, mid.y() - 2.0}};
                    const QPointF downArrow[]{
                        {mid.x() - 3.5, mid.y() + 2.0}, {mid.x(), mid.y() + 5.5}, {mid.x() + 3.5, mid.y() + 2.0}};
                    painter.drawPolyline(upArrow, 3);
                    painter.drawPolyline(downArrow, 3);
                }
            } else {
                painter.drawLine(start, end);
            }
        } else {
            QPen dashPen(QColor("#3d404a"), 1.5, Qt::CustomDashLine, Qt::RoundCap);
            dashPen.setDashPattern({4.0, 4.0});
            painter.setPen(dashPen);
            painter.drawLine(start, end);
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor("#575b68"));
            painter.drawEllipse(mid, 2.5, 2.5);
        }
    }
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

namespace {

QPixmap renderCardDragSnapshot(QWidget* card) {
    const qreal dpr = card->devicePixelRatioF();
    const QSize logicalSize = card->size();
    const QPixmap grabbed = card->grab();
    QPixmap snapshot(logicalSize * dpr);
    snapshot.setDevicePixelRatio(dpr);
    snapshot.fill(Qt::transparent);

    QPainter painter(&snapshot);
    painter.setRenderHint(QPainter::Antialiasing, true);
    QPainterPath clipPath;
    clipPath.addRoundedRect(QRectF(0.0, 0.0, logicalSize.width(), logicalSize.height()), 12.0, 12.0);
    painter.setClipPath(clipPath);
    painter.drawPixmap(0, 0, grabbed);
    painter.setClipping(false);
    painter.setPen(QPen(QColor("#45c4af"), 2.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(QRectF(1.0, 1.0, logicalSize.width() - 2.0, logicalSize.height() - 2.0), 11.0, 11.0);
    return snapshot;
}

}

QLabel* TopologyCanvas::showMultiPeerDragGhost(QWidget* overlayParent, DraggableHostCard* card, const QPoint& dropPos,
                                               const QPoint& grabOffset, std::optional<int> dropSide,
                                               bool horizontalOnly) {
    if (!overlayParent || !card || !_local_card.frame)
        return _drag_ghost_label;
    const QRect local(overlayParent->mapFromGlobal(_local_card.frame->mapToGlobal(QPoint())),
                      _local_card.frame->size());
    const std::array<QString, 4> zoneNames{tr("← Left"), tr("→ Right"), tr("↑ Top"), tr("↓ Bottom")};
    const int zoneCount = horizontalOnly ? 2 : 4;
    std::array<QRect, 4> zoneRects;
    for (int side = 0; side < 4; ++side) {
        if (!_drop_zones[side]) {
            _drop_zones[side] = new QLabel(zoneNames[side], overlayParent);
            _drop_zones[side]->setAlignment(Qt::AlignCenter);
            _drop_zones[side]->setAttribute(Qt::WA_TransparentForMouseEvents);
        }
        if (side >= zoneCount) {
            _drop_zones[side]->hide();
            continue;
        }
        QRect zoneRect = sideSlotRect(side, card->size());
        if (zoneRect.isValid())
            zoneRect.moveTopLeft(overlayParent->mapFromGlobal(mapToGlobal(zoneRect.topLeft())));
        if (!zoneRect.isValid()) {
            constexpr int horizontalGap{52};
            constexpr int verticalGap{40};
            QPoint pos;
            if (side == EdgeDetector::Left)
                pos = QPoint(local.left() - card->width() - horizontalGap, local.center().y() - (card->height() / 2));
            else if (side == EdgeDetector::Right)
                pos = QPoint(local.right() + 1 + horizontalGap, local.center().y() - (card->height() / 2));
            else if (side == EdgeDetector::Top)
                pos = QPoint(local.center().x() - (card->width() / 2), local.top() - card->height() - verticalGap);
            else
                pos = QPoint(local.center().x() - (card->width() / 2), local.bottom() + 1 + verticalGap);
            zoneRect = QRect(pos, card->size());
        }
        zoneRects[side] = zoneRect;
        const bool active = dropSide.has_value() && *dropSide == side;
        _drop_zones[side]->setText(zoneNames[side]);
        _drop_zones[side]->setGeometry(zoneRect);
        applyStyleSheetIfChanged(
            _drop_zones[side],
            active ? QStringLiteral("background: rgba(87, 209, 186, 0.16); color: #7ddbc9; "
                                    "border: 2px solid #45c4af; border-radius: 12px; font-weight: 700;")
                   : QStringLiteral("background: rgba(27, 28, 32, 0.62); color: #a3a7b3; "
                                    "border: 2px dashed #4b4e59; border-radius: 12px; font-weight: 600;"));
        _drop_zones[side]->show();
        _drop_zones[side]->raise();
    }
    if (!_drag_ghost_label) {
        _drag_ghost_label = new QLabel(overlayParent);
        _drag_ghost_label->setAlignment(Qt::AlignCenter);
        _drag_ghost_label->setAttribute(Qt::WA_TransparentForMouseEvents);
        _drag_ghost_label->setStyleSheet("background: transparent; border: none; padding: 0;");
    }
    if (_drag_ghost_card != card || _drag_ghost_label->isHidden()) {
        _drag_ghost_card = card;
        _drag_ghost_label->setPixmap(renderCardDragSnapshot(card));
        update();
    }
    const QPoint freePos = overlayParent->mapFromGlobal(dropPos) - grabOffset;
    QRect ghostRect(freePos, card->size());
    int bestSide = -1;
    double bestDistance = 120.0 * 120.0;
    for (int side = 0; side < zoneCount; ++side) {
        if (!zoneRects[side].isValid())
            continue;
        const double dx = static_cast<double>(freePos.x()) - zoneRects[side].left();
        const double dy = static_cast<double>(freePos.y()) - zoneRects[side].top();
        const double distance = (dx * dx) + (dy * dy);
        if (distance <= bestDistance) {
            bestDistance = distance;
            bestSide = side;
        }
    }
    if (bestSide >= 0)
        ghostRect = zoneRects[bestSide];
    _drag_ghost_label->setGeometry(ghostRect);
    _drag_ghost_label->show();
    _drag_ghost_label->raise();
    return _drag_ghost_label;
}

void TopologyCanvas::hideMultiPeerDragGhost() {
    for (auto* zone : _drop_zones) {
        if (zone)
            zone->hide();
    }
    _drag_ghost_card = nullptr;
    if (_drag_ghost_label)
        _drag_ghost_label->hide();
    update();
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
        if (auto* draggable = dynamic_cast<DraggableHostCard*>(card))
            draggable->setEndCallback({});
    }
}

}
