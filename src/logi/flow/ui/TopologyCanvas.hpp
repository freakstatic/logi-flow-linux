// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QBoxLayout>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QPoint>
#include <QPushButton>
#include <QString>

#include <optional>

namespace logi::flow::ui {

class DraggableHostCard;

// Owns the "Your computers" topology frame: local/peer host cards, legacy
// bridge layout, multi-peer grid layout, and drag-preview ghost/placeholder.
class TopologyCanvas final : public QFrame {
    Q_OBJECT

public:
    struct HostCardWidgets {
        QFrame* frame = nullptr;
        QLabel* title = nullptr;
        QLabel* detail = nullptr;
        QLabel* state = nullptr;
    };

    explicit TopologyCanvas(QWidget* parent = nullptr);

    QLabel* placementLabel() const noexcept { return _placement_label; }
    const HostCardWidgets& primaryPeerCard() const noexcept { return _primary_peer_card; }
    const HostCardWidgets& secondaryPeerCard() const noexcept { return _secondary_peer_card; }
    const HostCardWidgets& localCard() const noexcept { return _local_card; }
    QFrame* peerCardsContainer() const noexcept { return _peer_cards_container; }
    QBoxLayout* peerCardsLayout() const noexcept { return _peer_cards_layout; }
    QFrame* connectionWidget() const noexcept { return _connection_widget; }
    QBoxLayout* topologyClusterLayout() const noexcept { return _topology_cluster_layout; }
    QGridLayout* multiPeerLayout() const noexcept { return _multi_peer_layout; }
    QBoxLayout* connectionBridgeLayout() const noexcept { return _connection_bridge_layout; }
    QFrame* connectionLineLeft() const noexcept { return _connection_line_left; }
    QFrame* connectionLineRight() const noexcept { return _connection_line_right; }
    QPushButton* advertiseButton() const noexcept { return _advertise_btn; }
    QPushButton* unpairButton() const noexcept { return _unpair_btn; }
    QLabel* dragGhostLabel() const noexcept { return _drag_ghost_label; }

    [[nodiscard]] bool isMultiPeerLayoutActive() const noexcept { return _multi_peer_layout_active; }
    void activateMultiPeerLayout();
    void restoreLegacyLayout();
    void setLegacyDirection(int resolvedSide);

    QLabel* showMultiPeerDragGhost(QWidget* overlayParent, DraggableHostCard* card, const QString& hostName,
                                   const QPoint& dropPos, const QPoint& grabOffset, std::optional<int> dropSide);
    void hideMultiPeerDragGhost();

    void updateSinglePeerDragPreview(QWidget* overlayParent, const QPoint& globalPos);
    bool endSinglePeerDragPreview();
    void clearDragCallbacks();

private:
    static HostCardWidgets makeHostCard(const QString& accentObjectName, bool draggable);

    QLabel* _placement_label = nullptr;
    HostCardWidgets _primary_peer_card;
    HostCardWidgets _secondary_peer_card;
    HostCardWidgets _local_card;
    QFrame* _peer_cards_container = nullptr;
    QBoxLayout* _peer_cards_layout = nullptr;
    QFrame* _peer_card_placeholder = nullptr;
    QFrame* _connection_widget = nullptr;
    QBoxLayout* _topology_cluster_layout = nullptr;
    QGridLayout* _multi_peer_layout = nullptr;
    QBoxLayout* _connection_bridge_layout = nullptr;
    QFrame* _connection_line_left = nullptr;
    QFrame* _connection_line_right = nullptr;
    QPushButton* _advertise_btn = nullptr;
    QPushButton* _unpair_btn = nullptr;
    QLabel* _drag_ghost_label = nullptr;

    bool _multi_peer_layout_active = false;
    bool _drag_preview_active = false;
    QPoint _drag_grab_offset;
};

}  // namespace logi::flow::ui
