#pragma once

#include "logi/flow/ui/DaemonManager.hpp"
#include "logi/flow/ui/EdgeDetector.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QPushButton>
#include <QString>
#include <QVector>

namespace logi::flow::ui {

class SettingsDialog final : public QDialog {
    Q_OBJECT

public:
    SettingsDialog(QWidget* parent, bool edgeTestOnly, bool useClipboardPortal, bool waylandSession);

    QComboBox* edgeBackendCombo() const noexcept { return _edge_backend_combo; }
    QPushButton* portalArmButton() const noexcept { return _portal_arm_button; }
    QCheckBox* continuousEdgeTest() const noexcept { return _continuous_edge_test; }
    QComboBox* inputDeviceCombo() const noexcept { return _input_device_combo; }
    QComboBox* flowKeyboardCombo() const noexcept { return _flow_keyboard_combo; }
    QPushButton* refreshDevicesButton() const noexcept { return _refresh_devices_btn; }
    QCheckBox* clipboardStartupCheck() const noexcept { return _clipboard_startup_check; }
    QPushButton* clipboardPortalButton() const noexcept { return _clipboard_portal_button; }
    QLabel* daemonStatusLabel() const noexcept { return _daemon_status_label; }
    QPushButton* daemonToggleButton() const noexcept { return _daemon_toggle_btn; }

    void populateInputDevices(const QVector<EdgeDetector::MouseCandidate>& candidates, QString& selectedPath);
    void populateFlowKeyboards(const QVector<DaemonManager::HidDevice>& devices, const QString& configuredKeyboardPath);
    void updateDaemonStatus(bool ownsDaemon, bool daemonConnected);
    void updatePermissionStatus(const QString& pointerText, bool pointerActive, const QString& clipboardText,
                                bool clipboardActive);

private:
    QComboBox* _edge_backend_combo{nullptr};
    QPushButton* _portal_arm_button{nullptr};
    QCheckBox* _continuous_edge_test{nullptr};
    QComboBox* _input_device_combo{nullptr};
    QComboBox* _flow_keyboard_combo{nullptr};
    QPushButton* _refresh_devices_btn{nullptr};
    QCheckBox* _clipboard_startup_check{nullptr};
    QPushButton* _clipboard_portal_button{nullptr};
    QLabel* _pointer_permission_badge{nullptr};
    QLabel* _clipboard_permission_badge{nullptr};
    QLabel* _daemon_status_label{nullptr};
    QPushButton* _daemon_toggle_btn{nullptr};
};

}
