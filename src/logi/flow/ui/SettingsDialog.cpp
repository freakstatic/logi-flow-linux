#include "logi/flow/ui/SettingsDialog.hpp"

#include "logi/flow/ui/FlowWidgets.hpp"

#include <QFrame>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QStyle>
#include <QVBoxLayout>

namespace logi::flow::ui {

SettingsDialog::SettingsDialog(QWidget* parent, bool edgeTestOnly, bool useClipboardPortal, bool waylandSession)
    : QDialog(parent) {
    setObjectName("settingsWindow");
    setWindowTitle(tr("Settings — Logi Flow"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    setModal(false);
    setMinimumSize(edgeTestOnly ? 760 : 540, 360);
    resize(760, 520);

    auto* edgePanel = new QFrame;
    edgePanel->setObjectName("edgeControls");
    edgePanel->setAccessibleName(tr("Input and switching settings"));
    auto* edgeLayout = new QVBoxLayout(edgePanel);
    edgeLayout->setContentsMargins(20, 18, 20, 18);
    edgeLayout->setSpacing(12);
    edgeLayout->setAlignment(Qt::AlignTop);

    auto* settingsHeading = new QHBoxLayout;
    auto* settingsTitle = new QLabel(tr("Input & switching"));
    settingsTitle->setObjectName("sectionTitle");
    settingsHeading->addWidget(settingsTitle);
    settingsHeading->addStretch();
    _refresh_devices_btn = new QPushButton(tr("Rescan devices"));
    _refresh_devices_btn->setObjectName("ghostButton");
    settingsHeading->addWidget(_refresh_devices_btn);
    edgeLayout->addLayout(settingsHeading);

    auto* edges = new QHBoxLayout;
    edges->setSpacing(12);
    auto* edgeTitle = new QLabel(tr("Screen edges"));
    edgeTitle->setObjectName("fieldLabel");
    edgeTitle->setMinimumWidth(112);
    edges->addWidget(edgeTitle);

    _edge_backend_combo = new DarkComboBox;
    _edge_backend_combo->setObjectName("edgeBackendPicker");
    _edge_backend_combo->setAccessibleName(tr("Screen edge detection backend"));
    _edge_backend_combo->setMinimumHeight(40);
    _edge_backend_combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    _edge_backend_combo->addItem(tr("Portal (desktop consent)"), QStringLiteral("portal"));
    _edge_backend_combo->addItem(tr("Evdev (confirmed X11 cursor)"), QStringLiteral("evdev"));
    _edge_backend_combo->setCurrentIndex(waylandSession ? 0 : 1);

    _portal_arm_button = new QPushButton(tr("Arm portal edge"));
    _portal_arm_button->setObjectName("ghostButton");
    _portal_arm_button->setMinimumHeight(40);
    _portal_arm_button->setMinimumWidth(210);
    edges->addWidget(_edge_backend_combo, 1);
    edges->addWidget(_portal_arm_button);
    edgeLayout->addLayout(edges);

    _continuous_edge_test = new ToggleSwitch(tr("Test continuous portal cycles (no switching)"));
    _continuous_edge_test->setObjectName("continuousPortalTest");
    _continuous_edge_test->setVisible(edgeTestOnly);
    edgeLayout->addWidget(_continuous_edge_test);

    auto* inputDeviceRow = new QHBoxLayout;
    inputDeviceRow->setSpacing(8);
    inputDeviceRow->setContentsMargins(0, 0, 0, 0);
    auto* inputDeviceLabel = new QLabel(tr("Mouse"));
    inputDeviceLabel->setObjectName("fieldLabel");
    inputDeviceLabel->setMinimumWidth(112);
    _input_device_combo = new DarkComboBox;
    _input_device_combo->setObjectName("devicePicker");
    _input_device_combo->setAccessibleName(tr("Flow mouse"));
    _input_device_combo->setMinimumContentsLength(12);
    _input_device_combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    _input_device_combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    _input_device_combo->addItem(tr("Auto (probe)"), QString());
    inputDeviceRow->addWidget(inputDeviceLabel);
    inputDeviceRow->addWidget(_input_device_combo, 1);
    auto* inputDeviceBand = new QFrame;
    inputDeviceBand->setObjectName("settingsRow");
    auto* inputDeviceLayout = new QHBoxLayout(inputDeviceBand);
    inputDeviceLayout->setContentsMargins(0, 0, 0, 0);
    inputDeviceLayout->addLayout(inputDeviceRow);
    edgeLayout->addWidget(inputDeviceBand);

    auto* flowDeviceBand = new QFrame;
    flowDeviceBand->setObjectName("settingsRow");
    auto* flowDeviceLayout = new QHBoxLayout(flowDeviceBand);
    flowDeviceLayout->setContentsMargins(0, 0, 0, 0);
    flowDeviceLayout->setSpacing(8);
    auto* flowKeyboardLabel = new QLabel(tr("Keyboard"));
    flowKeyboardLabel->setObjectName("fieldLabel");
    flowKeyboardLabel->setMinimumWidth(112);
    _flow_keyboard_combo = new DarkComboBox;
    _flow_keyboard_combo->setObjectName("devicePicker");
    _flow_keyboard_combo->setAccessibleName(tr("Linked keyboard"));
    _flow_keyboard_combo->setMinimumContentsLength(12);
    _flow_keyboard_combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    _flow_keyboard_combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    _flow_keyboard_combo->addItem(tr("Not configured"), QString());
    flowDeviceLayout->addWidget(flowKeyboardLabel);
    flowDeviceLayout->addWidget(_flow_keyboard_combo, 1);
    edgeLayout->addWidget(flowDeviceBand);

    auto* clipboardBand = new QFrame;
    clipboardBand->setObjectName("clipboardSettings");
    clipboardBand->setVisible(useClipboardPortal);
    auto* clipboardLayout = new QVBoxLayout(clipboardBand);
    clipboardLayout->setContentsMargins(0, 8, 0, 0);
    clipboardLayout->setSpacing(10);
    auto* permDivider = new QFrame;
    permDivider->setObjectName("settingsDivider");
    clipboardLayout->addWidget(permDivider);
    auto* permTitle = new QLabel(tr("Desktop permissions"));
    permTitle->setObjectName("sectionTitle");
    clipboardLayout->addWidget(permTitle);
    auto* permRow = new QHBoxLayout;
    permRow->setSpacing(12);
    auto* pointerPermLabel = new QLabel(tr("Pointer"));
    pointerPermLabel->setObjectName("metricMeta");
    _pointer_permission_badge = new QLabel(tr("Waiting"));
    _pointer_permission_badge->setObjectName("permissionBadgeMuted");
    auto* clipboardPermLabel = new QLabel(tr("Clipboard"));
    clipboardPermLabel->setObjectName("metricMeta");
    _clipboard_permission_badge = new QLabel(tr("Inactive"));
    _clipboard_permission_badge->setObjectName("permissionBadgeMuted");
    permRow->addWidget(pointerPermLabel);
    permRow->addWidget(_pointer_permission_badge);
    permRow->addSpacing(12);
    permRow->addWidget(clipboardPermLabel);
    permRow->addWidget(_clipboard_permission_badge);
    permRow->addStretch();
    clipboardLayout->addLayout(permRow);
    _clipboard_startup_check = new QCheckBox(tr("Set up clipboard sharing at startup"));
    _clipboard_startup_check->setObjectName("clipboardStartup");
    _clipboard_startup_check->setChecked(QSettings().value("clipboard/setupAtStartup", true).toBool());
    _clipboard_startup_check->setToolTip(
        tr("Request clipboard approval once when Flow is on. "
           "Turning this off prevents future automatic requests; Disable ends the current clipboard session."));
    auto* clipboardHint =
        new QLabel(tr("Startup sets up clipboard sharing, then screen edges. GNOME may show "
                      "two separate approval dialogs. Denial or permission loss never retries automatically."));
    clipboardHint->setObjectName("metricMeta");
    clipboardHint->setWordWrap(true);
    _clipboard_portal_button = new QPushButton(tr("Enable clipboard now"));
    _clipboard_portal_button->setObjectName("clipboardPortalButton");
    _clipboard_portal_button->setVisible(useClipboardPortal);
    _clipboard_portal_button->setToolTip(
        tr("Separate clipboard approval only. No screen, keyboard or pointer control. "
           "GNOME may label the consent dialog Remote Desktop."));
    clipboardLayout->addWidget(_clipboard_startup_check);
    clipboardLayout->addWidget(clipboardHint);
    clipboardLayout->addWidget(_clipboard_portal_button);
    edgeLayout->addWidget(clipboardBand);

    auto* daemonDivider = new QFrame;
    daemonDivider->setObjectName("settingsDivider");
    edgeLayout->addWidget(daemonDivider);
    auto* daemonBand = new QFrame;
    daemonBand->setObjectName("serviceRow");
    auto* daemonLayout = new QHBoxLayout(daemonBand);
    daemonLayout->setContentsMargins(0, 8, 0, 0);
    daemonLayout->setSpacing(10);
    auto* daemonLabel = new QLabel(tr("Local service"));
    daemonLabel->setObjectName("metricMeta");
    daemonLabel->setMinimumWidth(112);
    _daemon_status_label = new QLabel(tr("Checking..."));
    _daemon_status_label->setObjectName("metricMeta");
    _daemon_toggle_btn = new QPushButton(tr("Start"));
    _daemon_toggle_btn->setObjectName("ghostButton");
    daemonLayout->addWidget(daemonLabel);
    daemonLayout->addWidget(_daemon_status_label, 1);
    daemonLayout->addWidget(_daemon_toggle_btn);
    edgeLayout->addWidget(daemonBand);

    auto* settingsLayout = new QVBoxLayout(this);
    settingsLayout->setContentsMargins(20, 18, 20, 18);
    settingsLayout->setSpacing(14);
    auto* settingsPageTitle = new QLabel(tr("Settings"));
    settingsPageTitle->setObjectName("pageTitle");
    settingsLayout->addWidget(settingsPageTitle);
    auto* settingsHint = new QLabel(tr("Changes apply immediately. Closing this window keeps Flow running."));
    settingsHint->setObjectName("metricMeta");
    settingsHint->setWordWrap(true);
    settingsLayout->addWidget(settingsHint);
    auto* settingsScroll = new QScrollArea;
    settingsScroll->setObjectName("settingsScroll");
    settingsScroll->setFrameShape(QFrame::NoFrame);
    settingsScroll->setWidgetResizable(true);
    settingsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    settingsScroll->setWidget(edgePanel);
    settingsLayout->addWidget(settingsScroll, 1);

    auto* settingsFooter = new QHBoxLayout;
    settingsFooter->addStretch();
    auto* settingsDone = new QPushButton(tr("Done"));
    settingsDone->setObjectName("settingsDone");
    settingsDone->setDefault(true);
    connect(settingsDone, &QPushButton::clicked, this, &QDialog::accept);
    settingsFooter->addWidget(settingsDone);
    settingsLayout->addLayout(settingsFooter);
    for (auto* button : edgePanel->findChildren<QPushButton*>())
        button->setAutoDefault(false);
}

void SettingsDialog::populateInputDevices(const QVector<EdgeDetector::MouseCandidate>& candidates,
                                          QString& selectedPath) {
    if (!_input_device_combo)
        return;
    const QSignalBlocker blocker(_input_device_combo);
    while (_input_device_combo->count() > 1)
        _input_device_combo->removeItem(1);
    for (const EdgeDetector::MouseCandidate& c : candidates) {
        if (c.name.toLower().contains(QStringLiteral("receiver")))
            continue;
        QString label = c.name.isEmpty() ? c.path : QStringLiteral("%1 (%2)").arg(c.name, c.path);
        if (!c.hidrawPath.isEmpty())
            label += QStringLiteral(" → %1").arg(c.hidrawPath);
        _input_device_combo->addItem(label, c.path);
    }
    int selectedIndex = 0;
    for (int i = 0; i < _input_device_combo->count(); ++i) {
        if (!selectedPath.isEmpty() && _input_device_combo->itemData(i).toString() == selectedPath) {
            selectedIndex = i;
            break;
        }
    }
    if (selectedIndex == 0)
        selectedPath.clear();
    _input_device_combo->setCurrentIndex(selectedIndex);
}

void SettingsDialog::populateFlowKeyboards(const QVector<DaemonManager::HidDevice>& devices,
                                           const QString& configuredKeyboardPath) {
    if (!_flow_keyboard_combo)
        return;
    const QSignalBlocker blocker(_flow_keyboard_combo);
    while (_flow_keyboard_combo->count() > 1)
        _flow_keyboard_combo->removeItem(1);
    for (const auto& dev : devices) {
        if (!dev.isLogitech || !dev.isKeyboard)
            continue;
        const QString label = QStringLiteral("%1 (%2)").arg(dev.name, dev.path);
        _flow_keyboard_combo->addItem(label, dev.path);
    }
    int selectedIdx = 0;
    for (int i = 1; i < _flow_keyboard_combo->count(); ++i) {
        if (_flow_keyboard_combo->itemData(i).toString() == configuredKeyboardPath) {
            selectedIdx = i;
            break;
        }
    }
    _flow_keyboard_combo->setCurrentIndex(selectedIdx);
}

void SettingsDialog::updateDaemonStatus(bool ownsDaemon, bool daemonConnected) {
    if (!_daemon_status_label || !_daemon_toggle_btn)
        return;
    if (ownsDaemon) {
        _daemon_status_label->setText(tr("Running (managed)"));
        applyStyleSheetIfChanged(_daemon_status_label, QStringLiteral("color: #7ddbc9; font-weight: 700;"));
        _daemon_toggle_btn->setText(tr("Stop"));
        _daemon_toggle_btn->setToolTip(tr("Stop the local service started by this UI"));
        _daemon_toggle_btn->setEnabled(true);
    } else if (daemonConnected) {
        _daemon_status_label->setText(tr("Running · managed externally"));
        applyStyleSheetIfChanged(_daemon_status_label, QStringLiteral("color: #7ddbc9; font-weight: 700;"));
        _daemon_toggle_btn->setText(tr("External"));
        _daemon_toggle_btn->setToolTip(
            tr("This service was started outside the UI; its lifecycle is controlled externally"));
        _daemon_toggle_btn->setEnabled(false);
    } else {
        _daemon_status_label->setText(tr("Unavailable"));
        applyStyleSheetIfChanged(_daemon_status_label, QStringLiteral("color: #ffb7b7; font-weight: 700;"));
        _daemon_toggle_btn->setText(tr("Start"));
        _daemon_toggle_btn->setToolTip(tr("Start the local Flow service"));
        _daemon_toggle_btn->setEnabled(true);
    }
}

void SettingsDialog::updatePermissionStatus(const QString& pointerText, bool pointerActive,
                                            const QString& clipboardText, bool clipboardActive) {
    auto applyBadge = [](QLabel* badge, const QString& text, bool active) {
        if (!badge)
            return;
        badge->setText(text);
        const QString name = active ? QStringLiteral("permissionBadgeOk") : QStringLiteral("permissionBadgeMuted");
        if (badge->objectName() != name) {
            badge->setObjectName(name);
            badge->style()->unpolish(badge);
            badge->style()->polish(badge);
        }
    };
    applyBadge(_pointer_permission_badge, pointerText, pointerActive);
    applyBadge(_clipboard_permission_badge, clipboardText, clipboardActive);
}

}
