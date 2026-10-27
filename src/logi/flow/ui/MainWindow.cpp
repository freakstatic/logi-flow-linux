#include "logi/flow/ui/MainWindow.hpp"

#include "logi/flow/ClipboardLimits.hpp"
#include "logi/flow/ui/ClipboardUtils.hpp"
#include "logi/flow/ui/DaemonManager.hpp"
#include "logi/flow/ui/EdgeDetector.hpp"
#include "logi/flow/ui/StatusLine.hpp"

#include <QApplication>
#include <QByteArray>
#include <QCheckBox>
#include <QClipboard>
#include <QCursor>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHostInfo>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScreen>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QStringList>
#include <QSizePolicy>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyle>
#include <QTcpSocket>
#include <QTextEdit>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QVector>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>

namespace logi::flow::ui {

namespace {

constexpr const char* kPeerPlacementSettingKey = "flow/peerPlacement";
constexpr int kMaxControlResponseBytes = 2 * 1024 * 1024;

class DraggableHostCard : public QFrame {
public:
    using PreviewCallback = std::function<void(const QPoint&)>;
    using DropCallback = std::function<void(const QPoint&)>;
    using EndCallback = std::function<void()>;

    explicit DraggableHostCard(QWidget* parent = nullptr) : QFrame(parent) { setCursor(Qt::OpenHandCursor); }

    void setPreviewCallback(PreviewCallback callback) { m_previewCallback = std::move(callback); }
    void setDropCallback(DropCallback callback) { m_dropCallback = std::move(callback); }
    void setEndCallback(EndCallback callback) { m_endCallback = std::move(callback); }

protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            m_pressPos = event->pos();
            m_dragging = false;
            setCursor(Qt::ClosedHandCursor);
        }
        QFrame::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if ((event->buttons() & Qt::LeftButton) != 0 &&
            (event->pos() - m_pressPos).manhattanLength() >= QApplication::startDragDistance()) {
            m_dragging = true;
        }
        if (m_dragging && m_previewCallback)
            m_previewCallback(mapToGlobal(event->pos()));
        QFrame::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        const bool dropped = m_dragging && event->button() == Qt::LeftButton;
        setCursor(Qt::OpenHandCursor);
        if (dropped && m_dropCallback)
            m_dropCallback(mapToGlobal(event->pos()));
        if (m_endCallback)
            m_endCallback();
        m_dragging = false;
        QFrame::mouseReleaseEvent(event);
    }

private:
    QPoint m_pressPos;
    bool m_dragging = false;
    PreviewCallback m_previewCallback;
    DropCallback m_dropCallback;
    EndCallback m_endCallback;
};

class ToggleSwitch : public QCheckBox {
public:
    explicit ToggleSwitch(const QString& text, QWidget* parent = nullptr) : QCheckBox(text, parent) {
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    }

    [[nodiscard]] QSize sizeHint() const override {
        constexpr int trackWidth = 46;
        constexpr int trackHeight = 24;
        constexpr int labelGap = 10;
        const int labelWidth = fontMetrics().horizontalAdvance(text());
        return {trackWidth + labelGap + labelWidth, std::max(trackHeight, fontMetrics().height()) + 4};
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        Q_UNUSED(event);

        constexpr int trackWidth = 46;
        constexpr int trackHeight = 24;
        constexpr int thumbSize = 20;
        constexpr int labelGap = 10;
        constexpr int margin = 2;

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const QRect trackRect(0, (height() - trackHeight) / 2, trackWidth, trackHeight);
        const QColor trackColor = isChecked() ? QColor("#14d7cf") : QColor("#1d1f1f");
        const QColor trackBorder = isChecked() ? QColor("#14d7cf") : QColor("#343837");
        const QColor thumbColor = isChecked() ? QColor("#091313") : QColor("#d8ddd6");
        const QRect thumbRect(isChecked() ? trackRect.right() - thumbSize - margin + 1 : trackRect.left() + margin,
                              trackRect.top() + margin, thumbSize, thumbSize);

        painter.setPen(QPen(trackBorder, 1));
        painter.setBrush(trackColor);
        painter.drawRoundedRect(trackRect, trackHeight / 2.0, trackHeight / 2.0);

        painter.setPen(Qt::NoPen);
        painter.setBrush(thumbColor);
        painter.drawEllipse(thumbRect);

        const QRect textRect(trackRect.right() + 1 + labelGap, 0, width() - trackRect.width() - labelGap, height());
        painter.setPen(QColor("#ecefe8"));
        painter.setFont(font());
        painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, text());
    }
};

QString serializePeerPlacement(std::optional<int> direction) {
    if (!direction.has_value())
        return "auto";
    switch (direction.value()) {
        case EdgeDetector::Left:
            return "left";
        case EdgeDetector::Right:
            return "right";
        case EdgeDetector::Top:
            return "top";
        case EdgeDetector::Bottom:
            return "bottom";
        default:
            return "auto";
    }
}

std::optional<int> parsePeerPlacement(const QString& value) {
    if (value == "left")
        return EdgeDetector::Left;
    if (value == "right")
        return EdgeDetector::Right;
    if (value == "top")
        return EdgeDetector::Top;
    if (value == "bottom")
        return EdgeDetector::Bottom;
    return std::nullopt;
}

std::optional<int> placementSideFromDropPoint(const QPoint& dropPos, const QWidget* reference) {
    if (reference == nullptr)
        return std::nullopt;
    const QPoint center = reference->mapToGlobal(reference->rect().center());
    const int dx = dropPos.x() - center.x();
    const int dy = dropPos.y() - center.y();
    if (std::abs(dx) >= std::abs(dy))
        return dx < 0 ? std::optional<int>(EdgeDetector::Left) : std::optional<int>(EdgeDetector::Right);
    return dy < 0 ? std::optional<int>(EdgeDetector::Top) : std::optional<int>(EdgeDetector::Bottom);
}

QString displayEasySwitchChannel(const QString& rawChannel) {
    bool ok = false;
    const int channel = rawChannel.toInt(&ok);
    if (!ok || channel < 0)
        return rawChannel;
    return QString::number(channel + 1);
}

QString localHostDisplayName() {
    const QString hostName = QHostInfo::localHostName().trimmed();
    return hostName.isEmpty() ? QStringLiteral("This computer") : hostName;
}

}  // namespace

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent),
      m_daemonManager(new DaemonManager(this)),
      m_pollTimer(new QTimer(this)),
      m_edgeDetector(new EdgeDetector(this)) {
    setupUi();
    loadPeerPlacementPreference();
    // The edge-device choice is session-only.
    m_edgeDetector->setPreferredDevice(QString());

    m_pollTimer->setInterval(100);
    connect(m_pollTimer, &QTimer::timeout, this, &MainWindow::onPollStatus);

    connect(m_edgeDetector, &EdgeDetector::edgeTriggered, this, &MainWindow::onEdgeTriggered);
    connect(m_edgeDetector, &EdgeDetector::errorOccurred, this, &MainWindow::onEdgeDetectorError);
    connect(m_edgeDetector, &EdgeDetector::statusMessage, this, &MainWindow::onEdgeDetectorStatus);
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, &MainWindow::onClipboardChanged);

    connect(m_daemonManager, &DaemonManager::daemonReachable, this, &MainWindow::onDaemonReachable);
    connect(m_daemonManager, &DaemonManager::daemonStarted, this, &MainWindow::onDaemonStarted);
    connect(m_daemonManager, &DaemonManager::daemonStopped, this, &MainWindow::onDaemonStopped);
    connect(m_daemonManager, &DaemonManager::errorOccurred, this, &MainWindow::onDaemonError);
    connect(m_daemonManager, &DaemonManager::hidDevicesEnumerated, this, &MainWindow::onHidDevicesEnumerated);
    connect(m_daemonManager, &DaemonManager::configuredDevicesEnumerated, this,
            &MainWindow::onConfiguredDevicesEnumerated);
    connect(m_daemonManager, &DaemonManager::deviceCommandFinished, this, &MainWindow::onDeviceCommandFinished);

    if (m_edgeDetector->start()) {
        m_logView->append(
            QString("[%1] Edge detection started").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        m_edgeLabel->setText(tr("Edge detect: active"));
    } else {
        m_logView->append(
            QString("[%1] Edge detection unavailable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        m_edgeLabel->setText(tr("Edge detect: unavailable"));
    }

    populateInputDeviceCombo();

    refreshHidDevices();

    QTimer::singleShot(500, this, [this]() {
        m_daemonManager->ensureDaemonRunning();
        m_pollTimer->start();
        onPollStatus();
    });
}

MainWindow::~MainWindow() {
    if (m_edgeDetector)
        m_edgeDetector->stop();
    m_pollTimer->stop();
    // Only pinned sources survive exit; stale unreferenced sets are removed.
    pruneReceivedClipboardDirectories();
    for (auto& directory : m_receivedClipboardDirs)
        directory->setAutoRemove(false);
}

void MainWindow::setupUi() {
    setWindowTitle(tr("Logi Flow"));
    setMinimumSize(1120, 720);

    auto* central = new QWidget(this);
    central->setObjectName("root");
    setCentralWidget(central);
    auto* mainLayout = new QVBoxLayout(central);
    mainLayout->setContentsMargins(24, 20, 24, 20);
    mainLayout->setSpacing(20);

    auto* topBar = new QHBoxLayout;
    topBar->setSpacing(16);
    auto* titleColumn = new QVBoxLayout;
    titleColumn->setSpacing(2);
    m_titleLabel = new QLabel(tr("Logi Flow"));
    m_titleLabel->setObjectName("pageTitle");
    m_subtitleLabel = new QLabel(tr(""));
    m_subtitleLabel->setObjectName("pageSubtitle");
    titleColumn->addWidget(m_titleLabel);
    titleColumn->addWidget(m_subtitleLabel);
    topBar->addLayout(titleColumn);
    topBar->addStretch();

    m_statusLabel = new QLabel(tr("Connecting to daemon..."));
    m_statusLabel->setObjectName("statusPill");
    topBar->addWidget(m_statusLabel, 0, Qt::AlignVCenter);

    m_flowToggleBtn = new ToggleSwitch(tr("Flow"));
    m_flowToggleBtn->setObjectName("flowToggle");
    connect(m_flowToggleBtn, &QCheckBox::clicked, this, [this](bool checked) {
        if (checked)
            onEnable();
        else
            onDisable();
    });
    topBar->addWidget(m_flowToggleBtn, 0, Qt::AlignVCenter);

    m_scanBtn = new QPushButton(tr("Refresh"));
    m_scanBtn->setObjectName("ghostButton");
    connect(m_scanBtn, &QPushButton::clicked, this, &MainWindow::onScan);
    topBar->addWidget(m_scanBtn, 0, Qt::AlignVCenter);
    mainLayout->addLayout(topBar);

    auto* contentColumn = new QVBoxLayout;
    contentColumn->setSpacing(20);

    auto* summaryBand = new QFrame;
    summaryBand->setObjectName("summaryBand");
    auto* summaryLayout = new QGridLayout(summaryBand);
    summaryLayout->setContentsMargins(20, 18, 20, 18);
    summaryLayout->setHorizontalSpacing(18);
    summaryLayout->setVerticalSpacing(10);

    m_connectedLabel = new QLabel(tr("Flow state"));
    m_connectedLabel->setObjectName("metricValue");
    summaryLayout->addWidget(m_connectedLabel, 0, 0);
    m_flowChannelLabel = new QLabel(tr("Channel"));
    m_flowChannelLabel->setObjectName("metricValue");
    summaryLayout->addWidget(m_flowChannelLabel, 0, 1);

    m_advertisingLabel = new QLabel(tr("Advertising"));
    m_advertisingLabel->setObjectName("metricMeta");
    summaryLayout->addWidget(m_advertisingLabel, 1, 0);
    m_enabledLabel = new QLabel(tr("Flow enabled"));
    m_enabledLabel->setObjectName("metricMeta");
    summaryLayout->addWidget(m_enabledLabel, 1, 1);
    m_sessionFramesLabel = new QLabel(tr("Frames"));
    m_sessionFramesLabel->setObjectName("metricMeta");
    summaryLayout->addWidget(m_sessionFramesLabel, 1, 2);
    m_edgeLabel = new QLabel(tr("Edge detection"));
    m_edgeLabel->setObjectName("metricMeta");
    summaryLayout->addWidget(m_edgeLabel, 2, 0);
    m_clipboardLabel = new QLabel(tr("Clipboard"));
    m_clipboardLabel->setObjectName("metricMeta");
    summaryLayout->addWidget(m_clipboardLabel, 2, 1);
    summaryLayout->setColumnStretch(0, 1);
    summaryLayout->setColumnStretch(1, 1);
    summaryLayout->setColumnStretch(2, 1);
    contentColumn->addWidget(summaryBand);

    auto* inputDeviceRow = new QHBoxLayout;
    inputDeviceRow->setSpacing(8);
    inputDeviceRow->setContentsMargins(0, 0, 0, 0);
    auto* inputDeviceLabel = new QLabel(tr("Mouse"));
    inputDeviceLabel->setObjectName("metricMeta");
    inputDeviceLabel->setMinimumWidth(140);
    m_inputDeviceCombo = new QComboBox;
    m_inputDeviceCombo->setObjectName("devicePicker");
    m_inputDeviceCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_inputDeviceCombo->addItem(tr("Auto (probe)"), QString());
    connect(m_inputDeviceCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            &MainWindow::onInputDeviceChanged);
    inputDeviceRow->addWidget(inputDeviceLabel);
    inputDeviceRow->addWidget(m_inputDeviceCombo, 1);
    auto* inputDeviceBand = new QFrame;
    inputDeviceBand->setObjectName("summaryBand");
    auto* inputDeviceLayout = new QHBoxLayout(inputDeviceBand);
    inputDeviceLayout->setContentsMargins(14, 6, 14, 6);
    inputDeviceLayout->addLayout(inputDeviceRow);
    contentColumn->addWidget(inputDeviceBand);

    auto* flowDeviceBand = new QFrame;
    flowDeviceBand->setObjectName("summaryBand");
    auto* flowDeviceLayout = new QHBoxLayout(flowDeviceBand);
    flowDeviceLayout->setContentsMargins(14, 6, 14, 6);
    flowDeviceLayout->setSpacing(8);

    auto* flowKeyboardLabel = new QLabel(tr("Keyboard"));
    flowKeyboardLabel->setObjectName("metricMeta");
    flowKeyboardLabel->setMinimumWidth(140);
    m_flowKeyboardCombo = new QComboBox;
    m_flowKeyboardCombo->setObjectName("devicePicker");
    m_flowKeyboardCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_flowKeyboardCombo->addItem(tr("Not configured"), QString());
    connect(m_flowKeyboardCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            &MainWindow::onFlowKeyboardChanged);
    flowDeviceLayout->addWidget(flowKeyboardLabel);
    flowDeviceLayout->addWidget(m_flowKeyboardCombo, 1);

    m_refreshDevicesBtn = new QPushButton(tr("Rescan"));
    m_refreshDevicesBtn->setObjectName("ghostButton");
    connect(m_refreshDevicesBtn, &QPushButton::clicked, this, [this]() {
        refreshHidDevices();
        m_logView->append(
            QString("[%1] Rescanning HID devices...").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
    });
    flowDeviceLayout->addWidget(m_refreshDevicesBtn);

    contentColumn->addWidget(flowDeviceBand);

    auto* daemonBand = new QFrame;
    daemonBand->setObjectName("summaryBand");
    auto* daemonLayout = new QHBoxLayout(daemonBand);
    daemonLayout->setContentsMargins(14, 6, 14, 6);
    daemonLayout->setSpacing(10);
    auto* daemonLabel = new QLabel(tr("Daemon"));
    daemonLabel->setObjectName("metricMeta");
    daemonLabel->setMinimumWidth(100);
    m_daemonStatusLabel = new QLabel(tr("Checking..."));
    m_daemonStatusLabel->setObjectName("metricValue");
    m_daemonToggleBtn = new QPushButton(tr("Start"));
    m_daemonToggleBtn->setObjectName("ghostButton");
    connect(m_daemonToggleBtn, &QPushButton::clicked, this, [this]() {
        if (m_daemonManager->ownsDaemon()) {
            m_daemonManager->stopDaemon();
        } else {
            m_daemonManager->ensureDaemonRunning();
        }
    });
    daemonLayout->addWidget(daemonLabel);
    daemonLayout->addWidget(m_daemonStatusLabel, 1);
    daemonLayout->addWidget(m_daemonToggleBtn);
    contentColumn->addWidget(daemonBand);

    auto* flowCanvas = new QFrame;
    flowCanvas->setObjectName("flowCanvas");
    auto* flowCanvasLayout = new QVBoxLayout(flowCanvas);
    flowCanvasLayout->setContentsMargins(22, 22, 22, 22);
    flowCanvasLayout->setSpacing(18);

    auto* flowHeading = new QLabel(tr("Flow topology"));
    flowHeading->setObjectName("sectionTitle");
    flowCanvasLayout->addWidget(flowHeading, 0, Qt::AlignLeft);

    auto* hostRow = new QHBoxLayout;
    hostRow->setSpacing(22);
    hostRow->addStretch();

    auto makeHostCard = [&](const QString& accentObjectName, QLabel** titleOut, QLabel** detailOut, QLabel** stateOut,
                            bool draggable) {
        auto* card = draggable ? static_cast<QFrame*>(new DraggableHostCard) : new QFrame;
        card->setObjectName(accentObjectName);
        card->setMinimumSize(250, 150);
        card->setMaximumWidth(280);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto* cardLayout = new QVBoxLayout(card);
        cardLayout->setContentsMargins(14, 12, 14, 16);
        cardLayout->setSpacing(8);
        auto* title = new QLabel;
        title->setObjectName("hostCardTitle");
        title->setAlignment(Qt::AlignCenter);
        title->setWordWrap(true);
        auto* detail = new QLabel;
        detail->setObjectName("hostCardDetail");
        detail->setAlignment(Qt::AlignCenter);
        detail->setWordWrap(true);
        auto* state = new QLabel;
        state->setObjectName("hostCardState");
        state->setAlignment(Qt::AlignCenter);
        cardLayout->addStretch();
        cardLayout->addWidget(title, 0, Qt::AlignHCenter);
        cardLayout->addWidget(detail, 0, Qt::AlignHCenter);
        cardLayout->addWidget(state, 0, Qt::AlignHCenter);
        cardLayout->addStretch();
        *titleOut = title;
        *detailOut = detail;
        *stateOut = state;
        return card;
    };

    m_peerCardFrame =
        makeHostCard("peerCardMuted", &m_peerCardTitleLabel, &m_peerCardDetailLabel, &m_peerCardStateLabel, true);
    m_secondaryPeerCardFrame = makeHostCard("peerCardMuted", &m_secondaryPeerCardTitleLabel,
                                            &m_secondaryPeerCardDetailLabel, &m_secondaryPeerCardStateLabel, false);
    m_secondaryPeerCardFrame->hide();
    if (auto* draggablePeerCard = dynamic_cast<DraggableHostCard*>(m_peerCardFrame)) {
        draggablePeerCard->setToolTip(tr("Drag around This computer to choose the Flow trigger edge"));
        draggablePeerCard->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(draggablePeerCard, &QWidget::customContextMenuRequested, this,
                [this, draggablePeerCard](const QPoint& pos) {
                    QMenu menu(this);
                    QAction* togglePeerAction = menu.addAction(m_peerEnabled ? tr("Disable peer") : tr("Enable peer"));
                    const QAction* chosen = menu.exec(draggablePeerCard->mapToGlobal(pos));
                    if (chosen == togglePeerAction) {
                        if (m_peerEnabled)
                            onPeerDisable();
                        else
                            onPeerEnable();
                    }
                });
        draggablePeerCard->setPreviewCallback([this](const QPoint& dropPos) { updatePeerDragFeedback(dropPos); });
        draggablePeerCard->setDropCallback([this](const QPoint& dropPos) {
            applyPeerPlacement(placementSideFromDropPoint(dropPos, m_localCardFrame), true);
        });
        draggablePeerCard->setEndCallback([this]() { endPeerDragFeedback(); });
    }
    m_peerCardsContainer = new QFrame;
    m_peerCardsLayout = new QBoxLayout(QBoxLayout::TopToBottom);
    m_peerCardsLayout->setContentsMargins(0, 0, 0, 0);
    m_peerCardsLayout->setSpacing(18);
    m_peerCardsContainer->setLayout(m_peerCardsLayout);
    m_peerCardsLayout->addWidget(m_peerCardFrame);
    m_peerCardsLayout->addWidget(m_secondaryPeerCardFrame);

    m_connectionWidget = new QFrame;
    auto* connectionColumn = new QVBoxLayout(m_connectionWidget);
    connectionColumn->setSpacing(8);
    connectionColumn->setAlignment(Qt::AlignCenter);
    m_connectionBridgeLayout = new QBoxLayout(QBoxLayout::LeftToRight);
    m_connectionBridgeLayout->setContentsMargins(0, 0, 0, 0);
    m_connectionBridgeLayout->setSpacing(8);
    m_connectionLineLeft = new QFrame;
    m_connectionLineLeft->setObjectName("connectionLine");
    m_connectionLineLeft->setFixedWidth(18);
    m_connectionLineLeft->setFixedHeight(2);
    m_connectionBridgeLayout->addWidget(m_connectionLineLeft, 0, Qt::AlignVCenter);

    m_advertiseBtn = new QPushButton(tr("Connect"));
    m_advertiseBtn->setObjectName("connectionButton");
    m_advertiseBtn->setToolTip(tr("Scan and connect to a peer"));
    m_advertiseBtn->setFixedHeight(30);
    connect(m_advertiseBtn, &QPushButton::clicked, this, &MainWindow::onAdvertise);
    m_connectionBridgeLayout->addWidget(m_advertiseBtn, 0, Qt::AlignCenter);

    m_unpairBtn = new QPushButton;
    m_unpairBtn->setObjectName("disconnectButton");
    m_unpairBtn->setText(QString::fromUtf8("\xC3\x97"));
    m_unpairBtn->setToolTip(tr("Remove pairing"));
    m_unpairBtn->setFixedSize(30, 30);
    m_unpairBtn->setVisible(false);
    m_unpairBtn->setEnabled(false);
    connect(m_unpairBtn, &QPushButton::clicked, this, &MainWindow::onUnpair);
    m_connectionBridgeLayout->addWidget(m_unpairBtn, 0, Qt::AlignCenter);
    m_connectionLineRight = new QFrame;
    m_connectionLineRight->setObjectName("connectionLine");
    m_connectionLineRight->setFixedWidth(18);
    m_connectionLineRight->setFixedHeight(2);
    m_connectionBridgeLayout->addWidget(m_connectionLineRight, 0, Qt::AlignVCenter);
    connectionColumn->addLayout(m_connectionBridgeLayout);
    m_localCardFrame =
        makeHostCard("hostCardAccent", &m_localCardTitleLabel, &m_localCardDetailLabel, &m_localCardStateLabel, false);
    m_topologyClusterLayout = new QBoxLayout(QBoxLayout::LeftToRight);
    m_topologyClusterLayout->setContentsMargins(0, 0, 0, 0);
    m_topologyClusterLayout->setSpacing(22);
    m_topologyClusterLayout->addWidget(m_peerCardsContainer);
    m_topologyClusterLayout->addWidget(m_connectionWidget);
    m_topologyClusterLayout->addWidget(m_localCardFrame);
    hostRow->addLayout(m_topologyClusterLayout);
    hostRow->addStretch();
    flowCanvasLayout->addLayout(hostRow);
    contentColumn->addWidget(flowCanvas);

    auto* logPanel = new QFrame;
    logPanel->setObjectName("logPanel");
    auto* logLayout = new QVBoxLayout(logPanel);
    logLayout->setContentsMargins(20, 18, 20, 18);
    logLayout->setSpacing(12);
    auto* logTitle = new QLabel(tr("Activity"));
    logTitle->setObjectName("sectionTitle");
    logLayout->addWidget(logTitle, 0, Qt::AlignLeft);
    m_logView = new QTextEdit;
    m_logView->setReadOnly(true);
    m_logView->setObjectName("logView");
    logLayout->addWidget(m_logView, 1);
    contentColumn->addWidget(logPanel, 1);

    mainLayout->addLayout(contentColumn, 1);

    central->setStyleSheet(
        "#root { background: #141414; color: #f4f4f2; }"
        "#pageTitle { font-size: 30px; font-weight: 700; color: #fbfbf8; }"
        "#pageSubtitle { font-size: 14px; color: #8f948d; }"
        "#statusPill { background: #222423; border: 1px solid #2e3130; border-radius: 16px; "
        "padding: 8px 14px; color: #d5d8d1; font-weight: 600; }"
        "#flowToggle { color: #ecefe8; font-weight: 700; }"
        "#ghostButton { border-radius: 14px; padding: 10px 16px; border: 1px solid #343837; "
        "background: #1d1f1f; color: #ecefe8; font-weight: 600; }"
        "#ghostButton:hover { background: #232626; }"
        "#accentButton { border-radius: 14px; padding: 10px 18px; border: none; "
        "background: #14d7cf; color: #081312; font-weight: 700; }"
        "#accentButton:hover { background: #1ce4dc; }"
        "#connectionButton { border-radius: 15px; border: 1px solid #2ad7cd; background: #163332; color: #9ff4ed; "
        "font-size: 13px; font-weight: 700; padding: 0 14px; min-width: 92px; }"
        "#connectionButton:hover { background: #1b403f; }"
        "#disconnectButton { border-radius: 15px; border: 1px solid #3a3e3d; background: #1d1f1f; color: #d8ddd6; "
        "font-size: 18px; font-weight: 700; padding: 0; }"
        "#disconnectButton:hover { border-color: #2ad7cd; color: #9ff4ed; background: #202524; }"
        "#disconnectButton:disabled { color: #777d79; border-color: #2d3130; background: #171919; }"
        "#summaryBand, #flowCanvas, #logPanel { background: #1a1c1b; border: 1px solid #262928; border-radius: 8px; }"
        "#sectionTitle { font-size: 18px; font-weight: 700; color: #f7f7f4; }"
        "#metricValue { font-size: 17px; font-weight: 700; color: #fcfcfa; }"
        "#metricMeta { font-size: 14px; color: #9aa098; }"
        "#peerCardMuted, #hostCardAccent { border-radius: 8px; }"
        "#peerCardMuted { background: #080909; color: #f6f6f4; border: 1px solid #515555; }"
        "#peerCardMuted[dragging=\"true\"] { background: #0f1414; border: 2px solid #2ad7cd; }"
        "#hostCardAccent { background: #14d7cf; color: #091313; border: 1px solid #2de4dc; }"
        "#peerCardMuted #hostCardTitle, #peerCardMuted #hostCardState { color: #f6f6f4; }"
        "#hostCardAccent #hostCardTitle, #hostCardAccent #hostCardState { color: #091313; }"
        "#hostCardTitle { font-size: 16px; font-weight: 700; }"
        "#hostCardDetail { font-size: 12px; font-weight: 500; color: rgba(255,255,255,0.72); min-height: 0px; }"
        "#hostCardAccent #hostCardDetail { color: rgba(9,19,19,0.8); }"
        "#hostCardState { border: 1px solid rgba(255,255,255,0.75); border-radius: 2px; padding: 4px 8px; "
        "font-size: 11px; font-weight: 700; min-width: 92px; }"
        "#hostCardAccent #hostCardState { border-color: rgba(9,19,19,0.65); }"
        "#connectionLine { background: #d6d8d4; border: none; }"
        "#logView { background: #111313; border: 1px solid #232625; border-radius: 8px; color: #d6dbd3; "
        "padding: 10px; font-family: 'SF Mono', 'Monospace'; font-size: 12px; }");

    for (auto* button : central->findChildren<QPushButton*>())
        button->setCursor(Qt::PointingHandCursor);
    for (auto* toggle : central->findChildren<QCheckBox*>())
        toggle->setCursor(Qt::PointingHandCursor);

    statusBar()->setStyleSheet("QStatusBar { background: #111313; color: #8f948d; }");
    statusBar()->showMessage(tr("Polling daemon on 127.0.0.1:59900..."));
}

void MainWindow::sendControlCommand(const QString& command, quint64 uploadToken, const QList<QUrl>& uploadUrls) {
    // Avoid competing status requests while a device update is applied.
    const bool isDeviceCommand = command.trimmed().startsWith("device");
    if (isDeviceCommand && m_pollTimer)
        m_pollTimer->stop();

    auto* sock = new QTcpSocket(this);
    auto responseBuffer = std::make_shared<QByteArray>();
    sock->setProperty("command", command);
    const bool isRemoteClipboard = command.startsWith("clipboard pull") || command.startsWith("clipboard ack");
    auto request = std::make_shared<ClipboardControlRequest>(isRemoteClipboard, m_clipboardState.generation(), uploadToken);
    if (uploadToken != 0)
        m_clipboardUploadInFlight = true;
    // Until a later successful upload replaces it, even an uncertain/failed
    // response may have advertised these source paths to the daemon.
    m_advertisedClipboardUrls.append(uploadUrls);

    const auto complete = [this, sock, responseBuffer, isDeviceCommand, isRemoteClipboard,
                           request, uploadToken, uploadUrls](bool transportSuccess) {
        const QString cmd = sock->property("command").toString();
        const bool isStatus = cmd.trimmed().startsWith("status");
        const QString response = QString::fromUtf8(*responseBuffer).trimmed();
        const bool valid = transportSuccess && !sock->property("responseOverflow").toBool() && !response.isEmpty();
        const auto result = request->complete(m_clipboardState, valid, response);
        using Result = ClipboardControlRequest::Result;
        if (result == Result::AlreadyCompleted)
            return;
        if (isStatus)
            m_statusPollInFlight = false;
        if (uploadToken != 0) {
            m_clipboardUploadInFlight = false;
            const bool success = result == Result::UploadAccepted;
            if (success)
                m_advertisedClipboardUrls = uploadUrls;
            m_logView->append(success ? tr("Clipboard upload accepted") : tr("Clipboard upload failed; retry is allowed"));
            pruneReceivedClipboardDirectories();
            if (m_clipboardUploadQueued) {
                m_clipboardUploadQueued = false;
                QTimer::singleShot(0, this, &MainWindow::onClipboardChanged);
            }
        } else if (isRemoteClipboard) {
            // A local change, replacement peer, or newer request invalidates all
            // late replies and errors from this socket.
            if (result == Result::Response)
                handleControlResponse(cmd, response);
            else if (result == Result::Failure)
                resetRemoteClipboardTransfer();
        } else if (valid) {
            handleControlResponse(cmd, response);
        }
        if (!valid && isStatus) {
            m_daemonConnected = false;
            m_clipboardState.resetConnection();
            resetRemoteClipboardTransfer();
            m_pendingStatusClipboardId.clear();
            m_statusLabel->setText(tr("Daemon offline"));
            statusBar()->showMessage(tr("Daemon disconnected"));
            updateDaemonStatusDisplay();
        }
        if (!valid && !isStatus)
            m_logView->append(cmd.startsWith("clipboard") ? tr("Clipboard control request failed")
                                                         : tr("Daemon control request failed"));
        if (isDeviceCommand && m_pollTimer && !m_pollTimer->isActive())
            m_pollTimer->start();
        sock->abort();
        sock->deleteLater();
    };

    connect(sock, &QTcpSocket::connected, this, [sock]() {
        const QString cmd = sock->property("command").toString();
        sock->write(cmd.toUtf8());
        sock->flush();
    });

    connect(sock, &QTcpSocket::readyRead, this, [sock, responseBuffer, complete]() {
        const QByteArray incoming = sock->readAll();
        if (incoming.size() > kMaxControlResponseBytes - responseBuffer->size()) {
            sock->setProperty("responseOverflow", true);
            complete(false);
            return;
        }
        responseBuffer->append(incoming);
    });

    connect(sock, &QTcpSocket::disconnected, this, [complete]() { complete(true); });

#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
    connect(sock, QOverload<QAbstractSocket::SocketError>::of(&QAbstractSocket::error), this,
            [complete](QAbstractSocket::SocketError error) {
#else
    connect(sock, &QAbstractSocket::errorOccurred, this, [complete](QAbstractSocket::SocketError error) {
#endif
                // Qt reports normal peer closure as an error before disconnected.
                if (error != QAbstractSocket::RemoteHostClosedError)
                    complete(false);
            });

    // Device updates may wait for a protocol refresh.
    const bool isStatus = command.trimmed().startsWith("status");
    const int timeoutMs = isStatus ? 3000 : 10000;
    QTimer::singleShot(timeoutMs, sock, [complete]() { complete(false); });

    sock->connectToHost("127.0.0.1", 59900);
}

void MainWindow::handleControlResponse(const QString& command, const QString& response) {
    const bool isStatus = command.trimmed().startsWith("status");
    if (isStatus)
        m_statusPollInFlight = false;

    if (command.trimmed().startsWith("clipboard pull") || command.trimmed().startsWith("clipboard ack")) {
        handleClipboardControlResponse(command, response);
        return;
    }

    if (isStatus && (response.startsWith("ok ") || response == "ok")) {
        m_statusResponse = response;
        updateStatusDisplay();
        emit statusUpdated(m_flowConnected, m_peerHostName, m_statusResponse);
        m_daemonConnected = true;
        m_statusLabel->setText(tr("Daemon online"));
        m_statusLabel->setStyleSheet(
            "background: #163332; border: 1px solid #2ad7cd; border-radius: 16px; "
            "padding: 8px 14px; color: #9ff4ed; font-weight: 700;");
        statusBar()->showMessage(tr("Connected to daemon"));
        updateDaemonStatusDisplay();
        const auto statusFields = parseStatusLine(response);
        const QString clipboardId = statusFields.value("clipboardId");
        m_pendingStatusClipboardId = statusFields.value("clipboardPending") == "1" ? clipboardId : QString();
        if (m_flowConnected && !m_pendingStatusClipboardId.isEmpty() && m_clipboardState.beginRemote(clipboardId)) {
            m_clipboardTransferId = clipboardId;
            if (m_clipboardState.acknowledging())
                sendControlCommand(QString("clipboard ack clipboardId=%1\n").arg(clipboardId));
            else
                sendControlCommand("clipboard pull\n");
        }
        return;
    }

    if (isStatus) {
        m_daemonConnected = false;
        m_clipboardState.resetConnection();
        resetRemoteClipboardTransfer();
        if (m_pendingEnabledState.has_value()) {
            m_pendingEnabledState.reset();
            if (m_flowToggleBtn != nullptr)
                m_flowToggleBtn->setEnabled(true);
        }
        m_statusLabel->setText(tr("Daemon error"));
        m_statusLabel->setStyleSheet(
            "background: #352121; border: 1px solid #4d2d2d; border-radius: 16px; "
            "padding: 8px 14px; color: #ffb7b7; font-weight: 700;");
        statusBar()->showMessage(response);
        updateDaemonStatusDisplay();
        return;
    }

    if ((command.trimmed().startsWith("service-enable") || command.trimmed().startsWith("service-disable")) &&
        response.startsWith("error")) {
        m_pendingEnabledState.reset();
        if (m_flowToggleBtn != nullptr) {
            m_flowToggleBtn->setEnabled(true);
            m_flowToggleBtn->blockSignals(true);
            m_flowToggleBtn->setChecked(m_enabled);
            m_flowToggleBtn->blockSignals(false);
        }
    }

    if (command.trimmed().startsWith("switch") && response.startsWith("error"))
        m_waitingForSwitchAck = false;

    // Clipboard replies may contain reversible dataHex or quoted commands.
    if (command.trimmed().startsWith("clipboard"))
        m_logView->append(tr("Clipboard control request completed"));
    else
        m_logView->append(QString("[%1] Daemon: %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss")).arg(response));
}

void MainWindow::resetRemoteClipboardTransfer() {
    m_clipboardState.resetRemote();
    m_clipboardTransferId.clear();
    m_clipboardTransferFormat.clear();
    m_clipboardTransferData.clear();
    m_clipboardTransferOffset = 0;
    m_clipboardTransferFiles.clear();
    m_clipboardTransferFileIndex = 0;
    m_clipboardTransferFileOffset = 0;
}

void MainWindow::handleClipboardControlResponse(const QString& command, const QString& response) {
    const QString trimmedCommand = command.trimmed();
    if (trimmedCommand.startsWith("clipboard ack")) {
        if (!m_clipboardState.acknowledge(response))
            m_logView->append(tr("Clipboard acknowledgement failed"));
        resetRemoteClipboardTransfer();
        return;
    }

    m_clipboardState.finishPull();
    if (!response.startsWith("ok ")) {
        m_logView->append(tr("Clipboard transfer failed"));
        resetRemoteClipboardTransfer();
        return;
    }

    const auto fields = parseStatusLine(response);
    if (fields.value("clipboardId") != m_clipboardTransferId) {
        m_logView->append(QStringLiteral("Clipboard response belongs to a different update; retrying"));
        resetRemoteClipboardTransfer();
        return;
    }

    const QString type = fields.value("type");
    if (type == "text") {
        int totalSize = 0;
        if (!parseBoundedInteger(fields.value("totalSize"), kMaxClipboardTransferBytes, &totalSize)) {
            resetRemoteClipboardTransfer();
            return;
        }
        m_clipboardTransferFormat = fields.value("format");
        m_clipboardTransferData.resize(totalSize);
        m_clipboardTransferOffset = 0;
        if (totalSize == 0)
            finishRemoteTextClipboard();
        else
            requestNextClipboardChunk();
        return;
    }

    if (type == "file") {
        if (clipboardFilePullNeedsRetry(fields)) {
            // A descriptor list has arrived, but its file data is not complete
            // yet. Let the next status poll retry the metadata pull.
            resetRemoteClipboardTransfer();
            return;
        }
        int fileCount = 0;
        if (!parseBoundedInteger(fields.value("clipboardFileCount"), 128, &fileCount)) {
            resetRemoteClipboardTransfer();
            return;
        }
        m_clipboardTransferFiles.clear();
        m_clipboardTransferFiles.reserve(fileCount);
        std::uint64_t totalBytes = 0;
        for (int i = 0; i < fileCount; ++i) {
            const QString prefix = QStringLiteral("clipboardFile%1").arg(i);
            QByteArray nameBytes;
            int fileSize = 0;
            if (!decodeHexField(fields.value(prefix + "NameHex"), &nameBytes) ||
                !parseBoundedInteger(fields.value(prefix + "Size"), kMaxClipboardTransferBytes, &fileSize) ||
                static_cast<std::uint64_t>(fileSize) >
                    static_cast<std::uint64_t>(kMaxClipboardTransferBytes) - totalBytes) {
                resetRemoteClipboardTransfer();
                return;
            }
            totalBytes += static_cast<std::uint64_t>(fileSize);
            ReceivedClipboardFile file;
            file.name = QString::fromUtf8(nameBytes);
            file.data.resize(fileSize);
            m_clipboardTransferFiles.append(std::move(file));
        }
        m_clipboardTransferFileIndex = 0;
        m_clipboardTransferFileOffset = 0;
        if (m_clipboardTransferFiles.isEmpty())
            finishRemoteFileClipboard();
        else
            requestNextClipboardChunk();
        return;
    }

    QByteArray chunk;
    if (!decodeHexField(fields.value("hex"), &chunk) || chunk.isEmpty() ||
        static_cast<std::size_t>(chunk.size()) > kClipboardChunkBytes) {
        resetRemoteClipboardTransfer();
        return;
    }

    if (type == "text-chunk") {
        int offset = 0;
        int totalSize = 0;
        if (!parseBoundedInteger(fields.value("offset"), kMaxClipboardTransferBytes, &offset) ||
            !parseBoundedInteger(fields.value("totalSize"), kMaxClipboardTransferBytes, &totalSize) ||
            totalSize != m_clipboardTransferData.size() || offset != m_clipboardTransferOffset ||
            chunk.size() > totalSize - offset) {
            resetRemoteClipboardTransfer();
            return;
        }
        std::memcpy(m_clipboardTransferData.data() + offset, chunk.constData(),
                    static_cast<std::size_t>(chunk.size()));
        m_clipboardTransferOffset += chunk.size();
        if (m_clipboardTransferOffset == totalSize)
            finishRemoteTextClipboard();
        else
            requestNextClipboardChunk();
        return;
    }

    if (type == "file-chunk") {
        int fileIndex = 0;
        int offset = 0;
        int totalSize = 0;
        if (!parseBoundedInteger(fields.value("fileIndex"), 127, &fileIndex) ||
            !parseBoundedInteger(fields.value("offset"), kMaxClipboardTransferBytes, &offset) ||
            !parseBoundedInteger(fields.value("totalSize"), kMaxClipboardTransferBytes, &totalSize) ||
            fileIndex != m_clipboardTransferFileIndex || fileIndex >= m_clipboardTransferFiles.size() ||
            offset != m_clipboardTransferFileOffset ||
            totalSize != m_clipboardTransferFiles[fileIndex].data.size() ||
            chunk.size() > totalSize - offset) {
            resetRemoteClipboardTransfer();
            return;
        }
        auto& file = m_clipboardTransferFiles[fileIndex];
        std::memcpy(file.data.data() + offset, chunk.constData(), static_cast<std::size_t>(chunk.size()));
        m_clipboardTransferFileOffset += chunk.size();
        if (m_clipboardTransferFileOffset == totalSize) {
            ++m_clipboardTransferFileIndex;
            m_clipboardTransferFileOffset = 0;
        }
        requestNextClipboardChunk();
        return;
    }

    resetRemoteClipboardTransfer();
}

void MainWindow::requestNextClipboardChunk() {
    if (!m_clipboardTransferFormat.isEmpty()) {
        const int totalSize = m_clipboardTransferData.size();
        if (m_clipboardTransferOffset >= totalSize) {
            finishRemoteTextClipboard();
            return;
        }
        const int length = std::min(static_cast<int>(kClipboardChunkBytes), totalSize - m_clipboardTransferOffset);
        m_clipboardState.nextPull();
        sendControlCommand(QString("clipboard pull text-offset=%1 length=%2\n")
                               .arg(m_clipboardTransferOffset)
                               .arg(length));
        return;
    }

    while (m_clipboardTransferFileIndex < m_clipboardTransferFiles.size() &&
           m_clipboardTransferFileOffset >=
               m_clipboardTransferFiles[m_clipboardTransferFileIndex].data.size()) {
        ++m_clipboardTransferFileIndex;
        m_clipboardTransferFileOffset = 0;
    }
    if (m_clipboardTransferFileIndex >= m_clipboardTransferFiles.size()) {
        finishRemoteFileClipboard();
        return;
    }

    const auto& file = m_clipboardTransferFiles[m_clipboardTransferFileIndex];
    const int length = std::min(static_cast<int>(kClipboardChunkBytes),
                                file.data.size() - m_clipboardTransferFileOffset);
    m_clipboardState.nextPull();
    sendControlCommand(QString("clipboard pull file-index=%1 offset=%2 length=%3\n")
                           .arg(m_clipboardTransferFileIndex)
                           .arg(m_clipboardTransferFileOffset)
                           .arg(length));
}

void MainWindow::finishRemoteTextClipboard() {
    if (m_clipboardTransferFormat.startsWith("text/plain")) {
        const QByteArray textBytes = trimmedPlainTextClipboardBytes(m_clipboardTransferData);
        const QString text = QString::fromUtf8(textBytes);
        m_applyingRemoteClipboard = true;
        QGuiApplication::clipboard()->setText(text);
        m_applyingRemoteClipboard = false;
        if (QGuiApplication::clipboard()->text() != text) {
            resetRemoteClipboardTransfer();
            return;
        }
        m_currentClipboardUrls.clear();
        m_clipboardState.rememberAppliedSignature(QStringLiteral("text:") + QString::fromLatin1(text.toUtf8().toHex()));
        pruneReceivedClipboardDirectories();
        m_logView->append(tr("Applied remote text clipboard (%1 bytes)").arg(textBytes.size()));
    } else {
        m_logView->append(tr("Unsupported remote clipboard format"));
        resetRemoteClipboardTransfer();
        return;
    }
    m_clipboardState.remoteApplied();
    sendControlCommand(QString("clipboard ack clipboardId=%1\n").arg(m_clipboardTransferId));
}

void MainWindow::finishRemoteFileClipboard() {
    pruneReceivedClipboardDirectories();
    // Never evict a pinned source to satisfy the bound. Leave the daemon's
    // pending update intact until old clipboard/advertisement references end.
    constexpr std::size_t kMaxRetainedClipboardSets = 8;
    if (m_receivedClipboardDirs.size() >= kMaxRetainedClipboardSets) {
        m_logView->append(tr("Received-file retention limit reached; pending clipboard retained by daemon"));
        resetRemoteClipboardTransfer();
        return;
    }
    ClipboardFileOperations operations;
    operations.createDirectory = [] {
        return std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/logi-flow-XXXXXX"));
    };
    operations.save = [](const QString& path, const QByteArray& data) {
        QSaveFile file(path);
        return writeClipboardFile(data, {[&file] { return file.open(QIODevice::WriteOnly); },
                                         [&file](const QByteArray& bytes) { return file.write(bytes); },
                                         [&file] { return file.commit(); }});
    };
    operations.apply = [this](const QList<QUrl>& urls) {
        auto* mimeData = new QMimeData;
        mimeData->setUrls(urls);
        mimeData->setData(QStringLiteral("x-special/gnome-copied-files"),
                          gnomeCopiedFilesClipboardData(urls));
        m_applyingRemoteClipboard = true;
        QGuiApplication::clipboard()->setMimeData(mimeData);
        m_applyingRemoteClipboard = false;
        const auto* applied = QGuiApplication::clipboard()->mimeData();
        if (!applied || applied->urls() != urls)
            return false;
        m_currentClipboardUrls = urls;
        m_clipboardState.rememberAppliedSignature(clipboardFileSignature(urls));
        m_clipboardLabel->setText(tr("Received %1 file(s)").arg(urls.size()));
        return true;
    };
    auto directory = materializeClipboardFiles(m_clipboardState, m_clipboardTransferFiles, operations);
    if (!directory) {
        m_logView->append(tr("Received files could not all be saved/applied; pending clipboard retained by daemon"));
        resetRemoteClipboardTransfer();
        return;
    }
    m_receivedClipboardDirs.push_back(std::move(directory));
    pruneReceivedClipboardDirectories();
    sendControlCommand(QString("clipboard ack clipboardId=%1\n").arg(m_clipboardTransferId));
}

void MainWindow::pruneReceivedClipboardDirectories() {
    std::erase_if(m_receivedClipboardDirs, [this](const auto& directory) {
        return !clipboardUrlsReferenceDirectory(m_currentClipboardUrls, directory->path()) &&
               !clipboardUrlsReferenceDirectory(m_advertisedClipboardUrls, directory->path());
    });
}

void MainWindow::onClipboardChanged() {
    if (m_applyingRemoteClipboard)
        return;

    const auto* mimeData = QGuiApplication::clipboard()->mimeData();
    if (!mimeData)
        return;
    QList<QUrl> localUrls;
    for (const auto& url : mimeData->urls()) {
        if (url.isLocalFile())
            localUrls.append(url);
    }
    m_currentClipboardUrls = localUrls;
    const QByteArray text = mimeData->hasText() ? mimeData->text().toUtf8() : QByteArray();
    const QString signature = !localUrls.isEmpty() ? clipboardFileSignature(localUrls)
                                                   : QStringLiteral("text:") + QString::fromLatin1(text.toHex());
    if (m_clipboardState.isKnownSignature(signature))
        return;

    // Local ownership wins, even for empty/unsupported content or while offline.
    // Do not acknowledge/discard the superseded daemon update, and ignore all
    // replies already in flight so they cannot overwrite this local change.
    m_clipboardState.localChanged(m_pendingStatusClipboardId);
    resetRemoteClipboardTransfer();
    pruneReceivedClipboardDirectories();
    if (!m_daemonConnected || !m_flowConnected)
        return;
    // Keep daemon advertisements ordered. A newer local object is re-read
    // after the previous request terminates rather than racing two uploads.
    if (m_clipboardUploadInFlight) {
        m_clipboardUploadQueued = true;
        return;
    }

    if (!localUrls.isEmpty()) {
        // Mixed local/nonlocal URL objects transfer only regular local files.
        // Their directories stay pinned until a later upload replaces them.
        QString command = QStringLiteral("clipboard format=file");
        for (const auto& url : localUrls) {
            const QFileInfo file(url.toLocalFile());
            if (!file.isFile() || file.isSymLink()) {
                m_logView->append(tr("Clipboard selection contains an unsupported/non-regular file"));
                return;
            }
            command += QStringLiteral(" file-hex=") + QString::fromLatin1(url.toLocalFile().toUtf8().toHex());
        }
        command += '\n';
        if (command.toUtf8().size() > kClipboardControlCommandBytes) {
            m_logView->append(tr("Clipboard file paths exceed the 2-MiB single-command limit"));
            return;
        }
        const quint64 token = m_clipboardState.beginUpload(signature);
        if (token != 0)
            sendControlCommand(command, token, localUrls);
        return;
    }

    // Nonlocal URL objects may still offer useful plain text. Never suppress a
    // legitimate literal such as "Operation not supported".
    const auto textCommand = clipboardTextUploadCommand(text);
    if (!textCommand) {
        if (!text.isEmpty())
            m_logView->append(tr("Clipboard text exceeds the single-command UTF-8 limit (%1 bytes)")
                                  .arg(maximumClipboardTextUploadBytes()));
        // Empty clear is not implemented by the current daemon; no invented
        // command or fake dedup success is recorded.
        return;
    }
    const quint64 token = m_clipboardState.beginUpload(signature);
    if (token != 0)
        sendControlCommand(*textCommand, token);
}

void MainWindow::onPollStatus() {
    if (m_statusPollInFlight)
        return;
    if (m_edgeDetector)
        m_edgeDetector->updateScreenGeometry();
    m_statusPollInFlight = true;
    sendControlCommand("status\n");
}

void MainWindow::onAdvertise() {
    sendControlCommand("advertise ms 30000 pair\n");
    m_logView->append(
        QString("[%1] Sent: pairing advertise 30s").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onScan() {
    sendControlCommand("scan\n");
    m_logView->append(QString("[%1] Sent: scan").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onUnpair() {
    sendControlCommand("unpair\n");
    m_logView->append(QString("[%1] Sent: unpair").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onEnable() {
    m_pendingEnabledState = true;
    if (m_flowToggleBtn != nullptr)
        m_flowToggleBtn->setEnabled(false);
    sendControlCommand("service-enable\n");
    m_logView->append(QString("[%1] Sent: service-enable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onDisable() {
    m_pendingEnabledState = false;
    if (m_flowToggleBtn != nullptr)
        m_flowToggleBtn->setEnabled(false);
    sendControlCommand("service-disable\n");
    m_logView->append(QString("[%1] Sent: service-disable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onPeerEnable() {
    sendControlCommand("peer-enable\n");
    m_logView->append(QString("[%1] Sent: peer-enable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onPeerDisable() {
    sendControlCommand("peer-disable\n");
    m_logView->append(QString("[%1] Sent: peer-disable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onEdgeTriggered(int side, int direction, double pos) {
    QString sideName;
    if (side == EdgeDetector::Left)
        sideName = "left";
    else if (side == EdgeDetector::Right)
        sideName = "right";
    else if (side == EdgeDetector::Top)
        sideName = "top";
    else
        sideName = "bottom";
    QString dirName = direction == 0 ? "reverse" : "forward";
    m_edgeLabel->setText(tr("Edge: %1 pos=%2").arg(sideName).arg(pos, 0, 'f', 3));

    if (!m_flowConnected) {
        m_logView->append(QString("[%1] Edge trigger (ignored, Flow not connected): %2 pos=%3")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(sideName)
                              .arg(pos, 0, 'f', 6));
        return;
    }

    if (!m_enabled) {
        m_logView->append(QString("[%1] Edge trigger ignored: Flow service is paused")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        return;
    }

    const auto expectedSide = expectedEdgeSide();
    const auto expectedDirection = expectedEdgeDirection();
    if (!expectedSide.has_value() || !expectedDirection.has_value()) {
        m_logView->append(QString("[%1] Edge trigger ignored: peer side unknown (local=%2 peer=%3)")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(m_flowChannel, m_peerChannel));
        return;
    }

    if (side != expectedSide.value()) {
        QString expectedName;
        if (expectedSide.value() == EdgeDetector::Left)
            expectedName = "left";
        else if (expectedSide.value() == EdgeDetector::Right)
            expectedName = "right";
        else if (expectedSide.value() == EdgeDetector::Top)
            expectedName = "top";
        else
            expectedName = "bottom";
        m_logView->append(QString("[%1] Edge trigger ignored: %2 edge, peer is on %3 edge")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(sideName, expectedName));
        return;
    }

    // Let the daemon use the known peerChannel/Easy-Switch mapping instead of
    // hardcoding a HID channel here. Flow channel = Easy-Switch host index + 1.
    QString cmd = QString("switch direction=%1 pos=%2\n").arg(direction).arg(pos, 0, 'f', 6);

    sendControlCommand(cmd);
    m_waitingForSwitchAck = true;

    m_logView->append(QString("[%1] Edge trigger: %2 pos=%3")
                          .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                          .arg(dirName)
                          .arg(pos, 0, 'f', 6));
}

void MainWindow::onEdgeDetectorError(const QString& message) {
    m_logView->append(
        QString("[%1] Edge detector error: %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss")).arg(message));
    m_edgeLabel->setText(tr("Edge detect: error"));
}

void MainWindow::onEdgeDetectorStatus(const QString& message) {
    m_logView->append(
        QString("[%1] Edge detector: %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss")).arg(message));
}

void MainWindow::positionCursorFromPeerFlow(int direction, double pos) {
    if (!std::isfinite(pos))
        return;
    const int placementSide = resolvedPeerPlacementSide().value_or(
        direction == EdgeDetector::Reverse ? EdgeDetector::Left : EdgeDetector::Right);
    QVector<QRect> screens;
    QRect total;
    for (auto* screen : QGuiApplication::screens()) {
        const QRect geometry = screen->geometry();
        if (!geometry.isValid() || geometry.isEmpty())
            continue;
        screens.append(geometry);
        total = total.isValid() ? total.united(geometry) : geometry;
    }
    if (total.isEmpty())
        return;

    pos = std::clamp(pos, 0.0, 1.0);
    const bool horizontalPlacement = placementSide == EdgeDetector::Left || placementSide == EdgeDetector::Right;
    const bool enterFromLeft = placementSide == EdgeDetector::Left;
    const bool enterFromTop = placementSide == EdgeDetector::Top;
    const int desiredPrimary =
        horizontalPlacement
            ? total.top() + static_cast<int>(pos * static_cast<double>(std::max(1, total.height() - 1)))
            : total.left() + static_cast<int>(pos * static_cast<double>(std::max(1, total.width() - 1)));

    auto hasScreenAt = [&screens](const QPoint& point) {
        return std::ranges::any_of(screens, [&point](const QRect& screen) { return screen.contains(point); });
    };

    auto primaryDistance = [desiredPrimary, horizontalPlacement](const QRect& screen) {
        if (horizontalPlacement) {
            if (desiredPrimary < screen.top())
                return screen.top() - desiredPrimary;
            if (desiredPrimary > screen.bottom())
                return desiredPrimary - screen.bottom();
        } else {
            if (desiredPrimary < screen.left())
                return screen.left() - desiredPrimary;
            if (desiredPrimary > screen.right())
                return desiredPrimary - screen.right();
        }
        return 0;
    };

    QRect targetScreen;
    int bestDistance = 0;
    for (const QRect& screen : screens) {
        const QPoint outside = horizontalPlacement ? QPoint(enterFromLeft ? screen.left() - 1 : screen.right() + 1,
                                                            std::clamp(desiredPrimary, screen.top(), screen.bottom()))
                                                   : QPoint(std::clamp(desiredPrimary, screen.left(), screen.right()),
                                                            enterFromTop ? screen.top() - 1 : screen.bottom() + 1);
        if (hasScreenAt(outside))
            continue;

        const int distance = primaryDistance(screen);
        if (!targetScreen.isValid() || distance < bestDistance) {
            targetScreen = screen;
            bestDistance = distance;
        }
    }

    if (!targetScreen.isValid()) {
        for (const QRect& screen : screens) {
            const int distance = primaryDistance(screen);
            if (!targetScreen.isValid() || distance < bestDistance) {
                targetScreen = screen;
                bestDistance = distance;
            }
        }
    }

    if (!targetScreen.isValid())
        return;

    const int margin = 2;
    int x = 0;
    int y = 0;
    if (horizontalPlacement) {
        x = enterFromLeft ? targetScreen.left() + margin : targetScreen.right() - margin;
        y = std::clamp(desiredPrimary, targetScreen.top(), targetScreen.bottom());
    } else {
        x = std::clamp(desiredPrimary, targetScreen.left(), targetScreen.right());
        y = enterFromTop ? targetScreen.top() + margin : targetScreen.bottom() - margin;
    }
    QCursor::setPos(x, y);
    if (m_edgeDetector)
        m_edgeDetector->setCursorPosition(static_cast<double>(x - total.left()), static_cast<double>(y - total.top()),
                                          true);
    m_logView->append(
        QString("[%1] Peer Flow positioned cursor: side=%2 direction=%3 pos=%4 -> x=%5 y=%6 screen=%7,%8 %9x%10")
            .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
            .arg(placementSide)
            .arg(direction)
            .arg(pos, 0, 'f', 6)
            .arg(x)
            .arg(y)
            .arg(targetScreen.x())
            .arg(targetScreen.y())
            .arg(targetScreen.width())
            .arg(targetScreen.height()));
}

std::optional<int> MainWindow::expectedEdgeDirection() const {
    const auto side = resolvedPeerPlacementSide();
    if (!side.has_value())
        return std::nullopt;
    return (side.value() == EdgeDetector::Left || side.value() == EdgeDetector::Top)
               ? std::optional<int>(EdgeDetector::Reverse)
               : std::optional<int>(EdgeDetector::Forward);
}

std::optional<int> MainWindow::expectedEdgeSide() const {
    return resolvedPeerPlacementSide();
}

std::optional<int> MainWindow::resolvedPeerPlacementSide() const {
    if (m_userPeerPlacementSide.has_value())
        return m_userPeerPlacementSide;
    if (m_peerPlacementDirection.has_value()) {
        if (m_peerPlacementDirection.value() == EdgeDetector::Reverse)
            return EdgeDetector::Left;
        return EdgeDetector::Right;
    }

    bool localOk = false;
    bool peerOk = false;
    const int localChannel = m_flowChannel.toInt(&localOk);
    const int peerChannel = m_peerChannel.toInt(&peerOk);
    if (!localOk || !peerOk || localChannel < 0 || peerChannel < 0)
        return m_flowPaired ? std::optional<int>(EdgeDetector::Right) : std::nullopt;
    if (localChannel == peerChannel)
        return m_flowPaired ? std::optional<int>(EdgeDetector::Right) : std::nullopt;
    if (peerChannel < localChannel)
        return EdgeDetector::Left;
    return EdgeDetector::Right;
}

void MainWindow::applyPeerPlacement(std::optional<int> side, bool persist) {
    if (persist) {
        m_userPeerPlacementSide = side;
        QSettings settings;
        settings.setValue(kPeerPlacementSettingKey, serializePeerPlacement(side));
    }
    if (m_topologyClusterLayout == nullptr || m_connectionBridgeLayout == nullptr || m_peerCardFrame == nullptr ||
        m_connectionWidget == nullptr || m_connectionLineLeft == nullptr || m_connectionLineRight == nullptr ||
        m_localCardFrame == nullptr) {
        return;
    }

    const int resolvedSide = side.value_or(EdgeDetector::Right);
    if (!m_appliedPeerPlacementSide.has_value() || m_appliedPeerPlacementSide.value() != resolvedSide) {
        switch (resolvedSide) {
            case EdgeDetector::Left:
                m_topologyClusterLayout->setDirection(QBoxLayout::LeftToRight);
                m_connectionBridgeLayout->setDirection(QBoxLayout::LeftToRight);
                m_connectionLineLeft->setFixedWidth(18);
                m_connectionLineLeft->setFixedHeight(2);
                m_connectionLineRight->setFixedWidth(18);
                m_connectionLineRight->setFixedHeight(2);
                break;
            case EdgeDetector::Right:
                m_topologyClusterLayout->setDirection(QBoxLayout::RightToLeft);
                m_connectionBridgeLayout->setDirection(QBoxLayout::RightToLeft);
                m_connectionLineLeft->setFixedWidth(18);
                m_connectionLineLeft->setFixedHeight(2);
                m_connectionLineRight->setFixedWidth(18);
                m_connectionLineRight->setFixedHeight(2);
                break;
            case EdgeDetector::Top:
                m_topologyClusterLayout->setDirection(QBoxLayout::TopToBottom);
                m_connectionBridgeLayout->setDirection(QBoxLayout::TopToBottom);
                m_connectionLineLeft->setFixedWidth(2);
                m_connectionLineLeft->setFixedHeight(18);
                m_connectionLineRight->setFixedWidth(2);
                m_connectionLineRight->setFixedHeight(18);
                break;
            case EdgeDetector::Bottom:
                m_topologyClusterLayout->setDirection(QBoxLayout::BottomToTop);
                m_connectionBridgeLayout->setDirection(QBoxLayout::BottomToTop);
                m_connectionLineLeft->setFixedWidth(2);
                m_connectionLineLeft->setFixedHeight(18);
                m_connectionLineRight->setFixedWidth(2);
                m_connectionLineRight->setFixedHeight(18);
                break;
            default:
                break;
        }
        m_appliedPeerPlacementSide = resolvedSide;
    }
}

void MainWindow::loadPeerPlacementPreference() {
    const QSettings settings;
    m_userPeerPlacementSide = parsePeerPlacement(settings.value(kPeerPlacementSettingKey, "auto").toString());
    applyPeerPlacement(resolvedPeerPlacementSide(), false);
}

void MainWindow::populateInputDeviceCombo() {
    if (m_inputDeviceCombo == nullptr || m_edgeDetector == nullptr)
        return;
    const QVector<EdgeDetector::MouseCandidate> candidates = m_edgeDetector->deviceCandidates();

    const QSignalBlocker blocker(m_inputDeviceCombo);
    while (m_inputDeviceCombo->count() > 1)
        m_inputDeviceCombo->removeItem(1);
    for (const EdgeDetector::MouseCandidate& c : candidates) {
        if (c.name.toLower().contains(QStringLiteral("receiver")))
            continue;
        QString label = c.name.isEmpty() ? c.path : QStringLiteral("%1 (%2)").arg(c.name, c.path);
        if (!c.hidrawPath.isEmpty())
            label += QStringLiteral(" → %1").arg(c.hidrawPath);
        m_inputDeviceCombo->addItem(label, c.path);
    }
    int selectedIndex = 0;
    for (int i = 0; i < m_inputDeviceCombo->count(); ++i) {
        if (!m_selectedInputDevicePath.isEmpty() &&
            m_inputDeviceCombo->itemData(i).toString() == m_selectedInputDevicePath) {
            selectedIndex = i;
            break;
        }
    }
    if (selectedIndex == 0)
        m_selectedInputDevicePath.clear();
    m_inputDeviceCombo->setCurrentIndex(selectedIndex);
}

void MainWindow::onInputDeviceChanged(int index) {
    if (m_inputDeviceCombo == nullptr || m_edgeDetector == nullptr || index < 0)
        return;
    const QString path = m_inputDeviceCombo->itemData(index).toString();
    m_selectedInputDevicePath = path;
    m_edgeDetector->stop();
    m_edgeDetector->setPreferredDevice(path);
    if (m_edgeDetector->start()) {
        m_logView->append(QString("[%1] Mouse → %2")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(index == 0 ? QStringLiteral("Auto (probe)") : path));
        m_edgeLabel->setText(tr("Edge detect: active"));
    } else {
        m_logView->append(
            QString("[%1] Edge detection unavailable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        m_edgeLabel->setText(tr("Edge detect: unavailable"));
    }
    populateInputDeviceCombo();

    // Auto affects edge detection only; it leaves the CLI-owned mouse unchanged.
    if (path.isEmpty())
        return;

    QString hidrawPath;
    for (const auto& c : m_edgeDetector->deviceCandidates()) {
        if (c.path == path) {
            hidrawPath = c.hidrawPath;
            break;
        }
    }
    if (hidrawPath.isEmpty()) {
        m_logView->append(QStringLiteral("Selected input device has no HID raw device; Flow mouse was not changed"));
        return;
    }
    m_daemonManager->addDevice(QStringLiteral("mouse"), hidrawPath);
}

void MainWindow::refreshHidDevices() {
    if (m_daemonManager) {
        m_daemonManager->enumerateHidDevices();
        m_daemonManager->queryConfiguredDevices();
    }
}

void MainWindow::populateFlowDeviceCombos() {
    if (m_flowKeyboardCombo == nullptr)
        return;

    {
        const QSignalBlocker blocker(m_flowKeyboardCombo);
        while (m_flowKeyboardCombo->count() > 1)
            m_flowKeyboardCombo->removeItem(1);
        for (const auto& dev : m_hidDevices) {
            if (!dev.isLogitech)
                continue;
            if (!dev.isKeyboard)
                continue;
            QString label = dev.name;
            label += QStringLiteral(" (%1)").arg(dev.path);
            m_flowKeyboardCombo->addItem(label, dev.path);
        }
        int selectedIdx = 0;
        for (int i = 1; i < m_flowKeyboardCombo->count(); ++i) {
            if (m_flowKeyboardCombo->itemData(i).toString() == m_configuredKeyboardDevicePath) {
                selectedIdx = i;
                break;
            }
        }
        m_flowKeyboardCombo->setCurrentIndex(selectedIdx);
    }
}

void MainWindow::onFlowKeyboardChanged(int index) {
    if (m_flowKeyboardCombo == nullptr)
        return;
    if (!m_flowKeyboardComboReady)
        return;

    const QString path = m_flowKeyboardCombo->itemData(index).toString();
    if (path.isEmpty()) {
        m_daemonManager->removeDevice(QStringLiteral("keyboard"));
    } else {
        m_daemonManager->addDevice(QStringLiteral("keyboard"), path);
    }
}

void MainWindow::onDaemonReachable(bool reachable) {
    updateDaemonStatusDisplay();
    if (reachable) {
        refreshHidDevices();
    }
}

void MainWindow::onDaemonStarted() {
    m_logView->append(QString("[%1] Daemon started").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
    updateDaemonStatusDisplay();
    QTimer::singleShot(1500, this, [this]() { refreshHidDevices(); });
}

void MainWindow::onDaemonStopped() {
    m_logView->append(QString("[%1] Daemon stopped").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
    updateDaemonStatusDisplay();
    if (m_restartManagedDaemonAfterMouseChange) {
        m_restartManagedDaemonAfterMouseChange = false;
        QTimer::singleShot(150, this, [this]() { m_daemonManager->ensureDaemonRunning(); });
    }
}

void MainWindow::onDaemonError(const QString& message) {
    m_logView->append(
        QString("[%1] Daemon error: %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss")).arg(message));
    updateDaemonStatusDisplay();
}

void MainWindow::onHidDevicesEnumerated(const QVector<DaemonManager::HidDevice>& devices) {
    m_hidDevices = devices;
    m_flowKeyboardComboReady = false;
    populateFlowDeviceCombos();
    m_flowKeyboardComboReady = true;

    const int logiCount = std::count_if(devices.begin(), devices.end(), [](const auto& d) { return d.isLogitech; });
    m_logView->append(QString("[%1] Found %2 HID device(s), %3 Logitech")
                          .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                          .arg(devices.size())
                          .arg(logiCount));
}

void MainWindow::onConfiguredDevicesEnumerated(const QString& flowMousePath, const QString& keyboardPath) {
    m_configuredFlowDevicePath = flowMousePath;
    m_configuredKeyboardDevicePath = keyboardPath;
    if (m_inputDeviceCombo != nullptr)
        m_inputDeviceCombo->setToolTip(flowMousePath.isEmpty()
                                           ? tr("Flow mouse: not configured in logi-flow-cli")
                                           : tr("Flow mouse configured by logi-flow-cli: %1").arg(flowMousePath));

    m_flowKeyboardComboReady = false;
    populateFlowDeviceCombos();
    m_flowKeyboardComboReady = true;
}

void MainWindow::onDeviceCommandFinished(const QString& action, const QString& kind, const QString& path,
                                         bool success, const QString& output) {
    const QString detail = output.isEmpty() ? (success ? tr("saved") : tr("command failed")) : output;
    if (!success) {
        m_logView->append(QString("[%1] Device configuration failed: %2")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"), detail));
        m_daemonManager->queryConfiguredDevices();
        return;
    }

    m_logView->append(QString("[%1] Device configuration: %2")
                          .arg(QDateTime::currentDateTime().toString("HH:mm:ss"), detail));
    m_daemonManager->queryConfiguredDevices();

    if (kind != QStringLiteral("mouse") || action != QStringLiteral("add"))
        return;

    if (m_daemonManager->ownsDaemon()) {
        // Apply the new mouse configuration captured at daemon startup.
        m_restartManagedDaemonAfterMouseChange = true;
        m_daemonManager->stopDaemon();
        m_logView->append(QString("[%1] Restarting managed daemon after mouse configuration: %2")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"), path));
    } else if (m_daemonConnected) {
        m_logView->append(QString("[%1] Mouse saved by the CLI; restart the external daemon to apply it")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
    } else {
        m_daemonManager->ensureDaemonRunning();
    }
}

void MainWindow::updateDaemonStatusDisplay() {
    if (m_daemonStatusLabel == nullptr || m_daemonToggleBtn == nullptr)
        return;

    if (m_daemonManager && m_daemonManager->ownsDaemon()) {
        m_daemonStatusLabel->setText(tr("Running (managed)"));
        m_daemonStatusLabel->setStyleSheet("color: #9ff4ed; font-weight: 700;");
        m_daemonToggleBtn->setText(tr("Stop"));
        m_daemonToggleBtn->setEnabled(true);
    } else if (m_daemonConnected) {
        m_daemonStatusLabel->setText(tr("Running (external)"));
        m_daemonStatusLabel->setStyleSheet("color: #9ff4ed; font-weight: 700;");
        m_daemonToggleBtn->setText(tr("Stop"));
        m_daemonToggleBtn->setEnabled(false);
    } else {
        m_daemonStatusLabel->setText(tr("Stopped"));
        m_daemonStatusLabel->setStyleSheet("color: #ffb7b7; font-weight: 700;");
        m_daemonToggleBtn->setText(tr("Start"));
        m_daemonToggleBtn->setEnabled(true);
    }
}

void MainWindow::updatePeerDragFeedback(const QPoint& globalPos) {
    if (m_peerCardFrame == nullptr || m_localCardFrame == nullptr || centralWidget() == nullptr ||
        m_peerCardsLayout == nullptr)
        return;

    if (!m_dragPreviewActive) {
        m_dragPreviewActive = true;
        m_dragGrabOffset = globalPos - m_peerCardFrame->mapToGlobal(QPoint(0, 0));
        if (m_peerCardPlaceholder == nullptr) {
            m_peerCardPlaceholder = new QFrame(centralWidget());
            m_peerCardPlaceholder->setFixedSize(m_peerCardFrame->size());
        }
        m_peerCardPlaceholder->setVisible(true);
        m_peerCardPlaceholder->setFixedSize(m_peerCardFrame->size());
        m_peerCardsLayout->insertWidget(0, m_peerCardPlaceholder);
        m_peerCardsLayout->removeWidget(m_peerCardFrame);
        m_peerCardFrame->setParent(centralWidget());
        m_peerCardFrame->show();
        m_peerCardFrame->raise();
        m_peerCardFrame->setProperty("dragging", true);
        m_peerCardFrame->style()->unpolish(m_peerCardFrame);
        m_peerCardFrame->style()->polish(m_peerCardFrame);
    }

    const QRect localRect(centralWidget()->mapFromGlobal(m_localCardFrame->mapToGlobal(QPoint(0, 0))),
                          m_localCardFrame->size());
    const QSize peerSize = m_peerCardFrame->size();
    const int gap = 22;
    const QPoint freePos = centralWidget()->mapFromGlobal(globalPos) - m_dragGrabOffset;

    struct Anchor {
        int side;
        QPoint topLeft;
    };
    const std::array<Anchor, 4> anchors{{
        Anchor{.side = EdgeDetector::Left,
               .topLeft =
                   QPoint(localRect.left() - gap - peerSize.width(), localRect.center().y() - (peerSize.height() / 2))},
        Anchor{.side = EdgeDetector::Right,
               .topLeft = QPoint(localRect.right() + 1 + gap, localRect.center().y() - (peerSize.height() / 2))},
        Anchor{.side = EdgeDetector::Top,
               .topLeft =
                   QPoint(localRect.center().x() - (peerSize.width() / 2), localRect.top() - gap - peerSize.height())},
        Anchor{.side = EdgeDetector::Bottom,
               .topLeft = QPoint(localRect.center().x() - (peerSize.width() / 2), localRect.bottom() + 1 + gap)},
    }};

    int bestDistance = std::numeric_limits<int>::max();
    Anchor bestAnchor = anchors[0];
    for (const Anchor& anchor : anchors) {
        const int dx = freePos.x() - anchor.topLeft.x();
        const int dy = freePos.y() - anchor.topLeft.y();
        const int distance = (dx * dx) + (dy * dy);
        if (distance < bestDistance) {
            bestDistance = distance;
            bestAnchor = anchor;
        }
    }

    constexpr int kSnapDistancePx = 120;
    const bool shouldSnap = bestDistance <= (kSnapDistancePx * kSnapDistancePx);
    m_dropHighlightSide =
        shouldSnap ? std::optional<int>(bestAnchor.side) : placementSideFromDropPoint(globalPos, m_localCardFrame);
    const QPoint finalPos = shouldSnap ? bestAnchor.topLeft : freePos;
    m_peerCardFrame->move(finalPos);
}

void MainWindow::endPeerDragFeedback() {
    if (!m_dragPreviewActive) {
        applyPeerPlacement(resolvedPeerPlacementSide(), false);
        return;
    }

    m_dragPreviewActive = false;
    if (m_peerCardFrame != nullptr) {
        m_peerCardFrame->setProperty("dragging", false);
        m_peerCardFrame->style()->unpolish(m_peerCardFrame);
        m_peerCardFrame->style()->polish(m_peerCardFrame);
        m_peerCardFrame->update();
    }
    if (m_peerCardPlaceholder != nullptr) {
        m_peerCardsLayout->removeWidget(m_peerCardPlaceholder);
        m_peerCardPlaceholder->hide();
    }
    if (m_peerCardFrame != nullptr && m_peerCardsLayout != nullptr)
        m_peerCardsLayout->insertWidget(0, m_peerCardFrame);
    m_dropHighlightSide.reset();
    applyPeerPlacement(resolvedPeerPlacementSide(), false);
}

void MainWindow::updateStatusDisplay() {
    if (m_statusResponse.isEmpty()) {
        m_knownPeers.clear();
        m_connectedLabel->setText(tr("Waiting for Flow session"));
        m_flowChannelLabel->setText(tr("Channel --"));
        m_advertisingLabel->setText(tr("Advertising idle"));
        m_enabledLabel->setText(tr("Flow enable state unknown"));
        m_sessionFramesLabel->setText(tr("Frames --"));
        m_edgeLabel->setText(tr("Edge detection idle"));
        m_clipboardLabel->setText(tr("Clipboard idle"));
        m_peerCardTitleLabel->setText(tr("No paired peer"));
        m_peerCardDetailLabel->setText(tr("Start advertising to discover another computer."));
        m_peerCardDetailLabel->setVisible(true);
        m_peerCardStateLabel->setText(tr("OFFLINE"));
        if (m_secondaryPeerCardFrame != nullptr)
            m_secondaryPeerCardFrame->hide();
        m_localCardTitleLabel->setText(localHostDisplayName());
        m_localCardDetailLabel->setText(QString());
        m_localCardDetailLabel->setVisible(false);
        m_localCardStateLabel->setText(tr("IDLE"));
        m_connectionLineLeft->setVisible(false);
        m_connectionLineRight->setVisible(false);
        m_advertiseBtn->setVisible(false);
        m_advertiseBtn->setEnabled(false);
        m_unpairBtn->setVisible(false);
        m_unpairBtn->setEnabled(false);
        return;
    }

    auto map = parseStatusLine(m_statusResponse);
    const bool firstStatus = !m_seenStatus;
    m_seenStatus = true;
    const bool previousFlowConnected = m_flowConnected;
    const QString previousClipboardPeer = m_peerHostName + '\n' + m_peerAddress + '\n' + m_sessionKeyId;

    m_flowConnected = map.value("connected", "0") == "1";
    m_flowPaired = map.value("paired", "0") == "1";
    if (m_flowConnected) {
        m_connectedLabel->setText(tr("Connected and routing input"));
    } else if (m_flowPaired) {
        m_connectedLabel->setText(tr("Paired and waiting for handoff"));
    } else {
        m_connectedLabel->setText(tr("Disconnected"));
    }

    m_knownPeers.clear();
    bool peerCountOk = false;
    const int peerCount = map.value("peerCount", "0").toInt(&peerCountOk);
    if (peerCountOk) {
        for (int index = 0; index < peerCount; ++index) {
            PeerCardStatus peer;
            peer.hostName = map.value(QString("peer%1.host").arg(index));
            peer.address = map.value(QString("peer%1.address").arg(index));
            peer.channel = map.value(QString("peer%1.channel").arg(index), "unknown");
            peer.enabled = map.value(QString("peer%1.enabled").arg(index), "true") == "true";
            peer.connected = map.value(QString("peer%1.connected").arg(index), "0") == "1";
            if (!peer.hostName.isEmpty() || !peer.address.isEmpty())
                m_knownPeers.push_back(peer);
        }
    }
    if (m_knownPeers.empty()) {
        PeerCardStatus fallbackPeer;
        fallbackPeer.hostName = map.value("peer", "—");
        fallbackPeer.address = map.value("peerAddress");
        fallbackPeer.channel = map.value("peerChannel", "unknown");
        fallbackPeer.enabled = map.value("enabled", "true") == "true";
        fallbackPeer.connected = m_flowConnected;
        if ((!fallbackPeer.hostName.isEmpty() && fallbackPeer.hostName != "—") || !fallbackPeer.address.isEmpty())
            m_knownPeers.push_back(fallbackPeer);
    }
    auto primaryPeerIt = std::ranges::find_if(m_knownPeers, [](const PeerCardStatus& peer) { return peer.connected; });
    if (primaryPeerIt == m_knownPeers.end() && !m_knownPeers.empty())
        primaryPeerIt = m_knownPeers.begin();
    PeerCardStatus primaryPeer;
    bool hasPrimaryPeer = false;
    if (primaryPeerIt != m_knownPeers.end()) {
        primaryPeer = *primaryPeerIt;
        hasPrimaryPeer = true;
    }

    m_peerHostName = hasPrimaryPeer ? primaryPeer.hostName : map.value("peer", "—");
    m_peerAddress = hasPrimaryPeer ? primaryPeer.address : map.value("peerAddress");
    m_peerChannel = hasPrimaryPeer ? primaryPeer.channel : map.value("peerChannel", "unknown");
    QString peerSummaryDisplay = m_peerHostName;
    if ((peerSummaryDisplay.isEmpty() || peerSummaryDisplay == "—") && !m_peerAddress.isEmpty())
        peerSummaryDisplay = m_peerAddress;
    if (peerSummaryDisplay.isEmpty())
        peerSummaryDisplay = "—";
    QString peerCardTitle = m_peerHostName;
    if (peerCardTitle.isEmpty() || peerCardTitle == "—")
        peerCardTitle = !m_peerAddress.isEmpty() ? m_peerAddress : tr("No paired peer");

    m_flowChannel = map.value("flowChannel", "—");
    m_flowChannelLabel->setText(tr("Flow channel %1").arg(m_flowChannel));

    m_advertising = map.value("advertising", "0") == "1";
    m_clipboardPending = map.value("clipboardPending", "0") == "1";
    const QString clipboardFormat = map.value("clipboardFormat");
    m_advertiseRemainingMs = map.value("advertiseRemainingMs", "0").toInt();
    m_advertisingLabel->setText(m_advertising ? tr("Advertising for %1s").arg(m_advertiseRemainingMs / 1000)
                                              : tr("Advertising idle"));

    m_enabled = map.value("flowEnabled", "1") == "1";
    m_peerEnabled = map.value("peerEnabled", map.value("enabled", "true")) == "true";
    if (m_pendingEnabledState.has_value() && m_enabled == m_pendingEnabledState.value())
        m_pendingEnabledState.reset();
    const bool displayedEnabled = m_pendingEnabledState.has_value() ? m_pendingEnabledState.value() : m_enabled;
    m_enabledLabel->setText(m_enabled ? tr("Flow service enabled") : tr("Flow service paused"));
    m_flowToggleBtn->blockSignals(true);
    m_flowToggleBtn->setChecked(displayedEnabled);
    m_flowToggleBtn->blockSignals(false);
    m_flowToggleBtn->setEnabled(!m_pendingEnabledState.has_value());

    m_sessionFrames = map.value("sessionFrames", "0").toInt();
    m_sessionFramesLabel->setText(tr("Session frames %1").arg(m_sessionFrames));

    m_sessionKeyId = map.value("sessionKeyId", "");
    if (previousFlowConnected != m_flowConnected ||
        previousClipboardPeer != m_peerHostName + '\n' + m_peerAddress + '\n' + m_sessionKeyId) {
        m_clipboardState.resetConnection();
        resetRemoteClipboardTransfer();
        m_pendingStatusClipboardId.clear();
    }
    if (m_clipboardPending && clipboardFormat == "file")
        m_clipboardLabel->setText(tr("Receiving files…"));
    else if (m_clipboardPending)
        m_clipboardLabel->setText(tr("Clipboard update pending"));
    else
        m_clipboardLabel->setText(tr("Clipboard in sync"));
    m_localCardTitleLabel->setText(localHostDisplayName());
    if (m_flowConnected) {
        m_localCardDetailLabel->setText(QString());
        m_localCardDetailLabel->setVisible(false);
    } else {
        m_localCardDetailLabel->setText(tr("Channel %1").arg(displayEasySwitchChannel(m_flowChannel)));
        m_localCardDetailLabel->setVisible(true);
    }
    QString localStateText;
    if (m_flowConnected)
        localStateText = tr("CONNECTED");
    else if (m_flowPaired)
        localStateText = tr("READY");
    else
        localStateText = tr("IDLE");
    m_localCardStateLabel->setText(localStateText);
    m_peerCardTitleLabel->setText(peerCardTitle);
    if (m_flowConnected) {
        m_peerCardDetailLabel->setText(QString());
        m_peerCardDetailLabel->setVisible(false);
    } else {
        if (!m_peerAddress.isEmpty() && peerCardTitle != m_peerAddress)
            m_peerCardDetailLabel->setText(
                tr("%1 | channel %2").arg(m_peerAddress, displayEasySwitchChannel(m_peerChannel)));
        else
            m_peerCardDetailLabel->setText(tr("Peer channel %1").arg(displayEasySwitchChannel(m_peerChannel)));
        m_peerCardDetailLabel->setVisible(true);
    }
    const bool primaryConnected = hasPrimaryPeer && primaryPeer.connected;
    QString peerStateText;
    if (primaryConnected)
        peerStateText = tr("CONNECTED");
    else if (!m_peerEnabled)
        peerStateText = tr("DISABLED");
    else if (m_flowPaired)
        peerStateText = tr("PAIRED");
    else
        peerStateText = tr("OFFLINE");
    m_peerCardStateLabel->setText(peerStateText);
    std::optional<PeerCardStatus> secondaryPeer;
    for (const PeerCardStatus& peer : m_knownPeers) {
        if (hasPrimaryPeer && peer.hostName == primaryPeer.hostName && peer.address == primaryPeer.address &&
            peer.channel == primaryPeer.channel) {
            continue;
        }
        secondaryPeer = peer;
        break;
    }
    if (m_secondaryPeerCardFrame != nullptr) {
        if (secondaryPeer.has_value()) {
            const QString secondaryTitle =
                !secondaryPeer->hostName.isEmpty() ? secondaryPeer->hostName : secondaryPeer->address;
            m_secondaryPeerCardTitleLabel->setText(secondaryTitle);
            if (!secondaryPeer->address.isEmpty() && secondaryTitle != secondaryPeer->address) {
                m_secondaryPeerCardDetailLabel->setText(
                    tr("%1 | channel %2")
                        .arg(secondaryPeer->address, displayEasySwitchChannel(secondaryPeer->channel)));
            } else {
                m_secondaryPeerCardDetailLabel->setText(
                    tr("Peer channel %1").arg(displayEasySwitchChannel(secondaryPeer->channel)));
            }
            m_secondaryPeerCardDetailLabel->setVisible(true);
            QString secondaryStateText;
            if (secondaryPeer->connected)
                secondaryStateText = tr("CONNECTED");
            else if (secondaryPeer->enabled)
                secondaryStateText = tr("PAIRED");
            else
                secondaryStateText = tr("DISABLED");
            m_secondaryPeerCardStateLabel->setText(secondaryStateText);
            m_secondaryPeerCardFrame->show();
        } else {
            m_secondaryPeerCardFrame->hide();
        }
    }
    const bool hasPeerIdentity = !m_peerAddress.isEmpty() || (!m_peerHostName.isEmpty() && m_peerHostName != "—");
    const bool showConnectionBridge = m_flowPaired || m_flowConnected || hasPeerIdentity;
    m_connectionLineLeft->setVisible(showConnectionBridge);
    m_connectionLineRight->setVisible(showConnectionBridge);
    m_advertiseBtn->setVisible(!m_flowPaired);
    m_advertiseBtn->setEnabled(!m_advertising);
    m_advertiseBtn->setText(m_advertising ? tr("Scanning") : tr("Connect"));
    m_advertiseBtn->setToolTip(m_advertising ? tr("Scanning for peers") : tr("Scan and connect to a peer"));
    m_unpairBtn->setVisible(m_flowPaired);
    m_unpairBtn->setEnabled(m_flowPaired);

    bool seqOk = false;
    const quint64 peerFlowSeq = map.value("peerFlowSeq", "0").toULongLong(&seqOk);
    if (seqOk && peerFlowSeq > 0) {
        bool dirOk = false;
        bool posOk = false;
        const int direction = map.value("peerFlowDirection", "-1").toInt(&dirOk);
        const double pos = map.value("peerFlowPos", "0.5").toDouble(&posOk);
        if (dirOk && posOk) {
            if (direction == EdgeDetector::Reverse)
                m_peerPlacementDirection = EdgeDetector::Forward;
            else
                m_peerPlacementDirection = EdgeDetector::Reverse;
            if (firstStatus) {
                m_lastPeerFlowSeq = peerFlowSeq;
            } else if (peerFlowSeq != m_lastPeerFlowSeq) {
                m_lastPeerFlowSeq = peerFlowSeq;
                positionCursorFromPeerFlow(direction, pos);
            }
        }
    }
    applyPeerPlacement(resolvedPeerPlacementSide(), false);

    bool ackSeqOk = false;
    const quint64 localFlowAckSeq = map.value("localFlowAckSeq", "0").toULongLong(&ackSeqOk);
    if (ackSeqOk && localFlowAckSeq > 0 && localFlowAckSeq != m_lastLocalFlowAckSeq) {
        m_lastLocalFlowAckSeq = localFlowAckSeq;
        if (m_waitingForSwitchAck) {
            m_waitingForSwitchAck = false;
            m_logView->append(QString("[%1] Flow switch acknowledged by peer")
                                  .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        }
    }

    if (const auto direction = resolvedPeerPlacementSide(); direction.has_value()) {
        QString directionName;
        if (direction.value() == EdgeDetector::Left)
            directionName = tr("left");
        else if (direction.value() == EdgeDetector::Right)
            directionName = tr("right");
        else if (direction.value() == EdgeDetector::Top)
            directionName = tr("top");
        else
            directionName = tr("bottom");
        m_edgeLabel->setText(tr("Peer appears on the %1 edge").arg(directionName));
    } else {
        m_edgeLabel->setText(tr("Edge detection active"));
    }
}

}  // namespace logi::flow::ui
