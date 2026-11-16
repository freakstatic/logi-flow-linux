#include "logi/flow/ui/MainWindow.hpp"

#include "logi/flow/ui/ClipboardController.hpp"
#include "logi/flow/ui/QtClipboardAccess.hpp"
#include "logi/flow/ui/PortalClipboard.hpp"
#include "logi/flow/ui/DaemonManager.hpp"
#include "logi/flow/ui/DaemonControlClient.hpp"
#include "logi/flow/ui/EdgeDetector.hpp"
#include "logi/flow/ui/PeerPlacement.hpp"
#include "logi/flow/ui/PortalEdgeDetector.hpp"
#include "logi/flow/ui/StatusLine.hpp"

#include <QApplication>
#include <QDebug>
#include <QByteArray>
#include <QCheckBox>
#include <QClipboard>
#include <QCursor>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHostInfo>
#include <QHostAddress>
#include <QInputDialog>
#include <QLineEdit>
#include <QIcon>
#include <QLabel>
#include <QKeySequence>
#include <QMenu>
#include <QMouseEvent>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>
#include <QPushButton>
#include <QPointer>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QSettings>
#include <QStringList>
#include <QSizePolicy>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyle>
#include <QTextEdit>
#include <QTextDocument>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

namespace logi::flow::ui {

void applyDarkWindowPalette() {
    // Qt Wayland's native bradient decoration reads the application palette,
    // not the central widget stylesheet. Keep the standard window manager
    // controls/move/resize behavior instead of replacing them with a fake frame.
    QPalette palette = QApplication::palette();
    palette.setColor(QPalette::Window, QColor("#12171b"));
    palette.setColor(QPalette::WindowText, QColor("#edf2f5"));
    palette.setColor(QPalette::Base, QColor("#171d21"));
    palette.setColor(QPalette::AlternateBase, QColor("#1b2226"));
    palette.setColor(QPalette::Text, QColor("#edf2f5"));
    palette.setColor(QPalette::Button, QColor("#242d32"));
    palette.setColor(QPalette::ButtonText, QColor("#edf2f5"));
    palette.setColor(QPalette::Light, QColor("#3d4c55"));
    palette.setColor(QPalette::Midlight, QColor("#2b363d"));
    palette.setColor(QPalette::Mid, QColor("#34434b"));
    palette.setColor(QPalette::Dark, QColor("#0b1013"));
    palette.setColor(QPalette::Shadow, QColor("#090d10"));
    palette.setColor(QPalette::Highlight, QColor("#14d7cf"));
    palette.setColor(QPalette::HighlightedText, QColor("#091313"));
    palette.setColor(QPalette::ToolTipBase, QColor("#232825"));
    palette.setColor(QPalette::ToolTipText, QColor("#f1f4ee"));
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        palette.setColor(QPalette::Disabled, role, QColor("#a5aea7"));
    QApplication::setPalette(palette);
}

namespace {

constexpr const char* kPeerPlacementSettingKey = "flow/peerPlacement";

QIcon settingsIcon() {
    // A small vector-painted gear avoids font-dependent Unicode glyphs or a
    // new image/theme dependency. Render at 2x for crisp high-DPI display.
    QPixmap pixmap(48, 48);
    pixmap.setDevicePixelRatio(2);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath gear;
    constexpr double pi = 3.14159265358979323846;
    for (int i = 0; i < 32; ++i) {
        const double angle = i * 2 * pi / 32;
        const double radius = (i % 4 == 1 || i % 4 == 2) ? 10.5 : 8;
        const QPointF point(12 + radius * std::cos(angle), 12 + radius * std::sin(angle));
        if (i == 0) gear.moveTo(point); else gear.lineTo(point);
    }
    gear.closeSubpath();
    gear.addEllipse(QPointF(12, 12), 3.5, 3.5);
    gear.setFillRule(Qt::OddEvenFill);
    painter.fillPath(gear, QColor("#d7e1e5"));
    painter.end();
    return QIcon(pixmap);
}

class DarkComboBox : public QComboBox {
public:
    using QComboBox::QComboBox;

protected:
    void paintEvent(QPaintEvent* event) override {
        QComboBox::paintEvent(event);
        // Native arrows can disappear when a light desktop theme meets our
        // dark stylesheet. Keep only the caret custom; popup/input behavior is Qt's.
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(isEnabled() ? QColor("#d8e0d9") : QColor("#a5aea7"), 2,
                            Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const qreal x = width() - 15.0, y = height() / 2.0;
        const QPointF points[]{{x - 4, y - 2}, {x, y + 2}, {x + 4, y - 2}};
        painter.drawPolyline(points, 3);
    }
};

class DraggableHostCard : public QFrame {
public:
    using PressCallback = std::function<void(const QPoint&)>;
    using PreviewCallback = std::function<void(const QPoint&)>;
    using DropCallback = std::function<void(const QPoint&)>;
    using EndCallback = std::function<void()>;

    explicit DraggableHostCard(QWidget* parent = nullptr) : QFrame(parent) { setCursor(Qt::OpenHandCursor); }

    void setPressCallback(PressCallback callback) { m_pressCallback = std::move(callback); }
    void setPreviewCallback(PreviewCallback callback) { m_previewCallback = std::move(callback); }
    void setDropCallback(DropCallback callback) { m_dropCallback = std::move(callback); }
    void setEndCallback(EndCallback callback) { m_endCallback = std::move(callback); }

protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            m_pressPos = event->pos();
            m_pressed = true;
            m_dragging = false;
            setCursor(Qt::ClosedHandCursor);
            if (m_pressCallback)
                m_pressCallback(event->globalPos());
            event->accept();
            return;
        }
        QFrame::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if (m_pressed && (event->buttons() & Qt::LeftButton) != 0) {
            if ((event->pos() - m_pressPos).manhattanLength() >= QApplication::startDragDistance())
                m_dragging = true;
            if (m_dragging && m_previewCallback)
                m_previewCallback(event->globalPos());
            event->accept();
            return;
        }
        QFrame::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (!m_pressed || event->button() != Qt::LeftButton) {
            QFrame::mouseReleaseEvent(event);
            return;
        }
        const bool dropped = m_dragging;
        m_pressed = m_dragging = false;
        setCursor(Qt::OpenHandCursor);
        if (dropped && m_dropCallback)
            m_dropCallback(event->globalPos());
        if (m_endCallback)
            m_endCallback();
        event->accept();
    }

    bool event(QEvent* event) override {
        if (m_pressed && (event->type() == QEvent::Hide || event->type() == QEvent::UngrabMouse)) {
            m_pressed = m_dragging = false;
            setCursor(Qt::OpenHandCursor);
            if (m_endCallback)
                m_endCallback();
        }
        return QFrame::event(event);
    }

private:
    QPoint m_pressPos;
    bool m_pressed = false;
    bool m_dragging = false;
    PressCallback m_pressCallback;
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
        return {trackWidth + labelGap + labelWidth + 6, std::max(trackHeight, fontMetrics().height()) + 4};
    }
    [[nodiscard]] QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    bool hitButton(const QPoint& position) const override { return rect().contains(position); }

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
        const QColor trackColor = !isEnabled() ? QColor("#303634")
                                              : isChecked() ? QColor("#14d7cf") : QColor("#222725");
        const QColor trackBorder = isChecked() && isEnabled() ? QColor("#14d7cf") : QColor("#69736d");
        const QColor thumbColor = isChecked() && isEnabled() ? QColor("#091313") : QColor("#b8c0ba");
        const QRect thumbRect(isChecked() ? trackRect.right() - thumbSize - margin + 1 : trackRect.left() + margin,
                              trackRect.top() + margin, thumbSize, thumbSize);

        painter.setPen(QPen(trackBorder, 1));
        painter.setBrush(trackColor);
        painter.drawRoundedRect(trackRect, trackHeight / 2.0, trackHeight / 2.0);

        painter.setPen(Qt::NoPen);
        painter.setBrush(thumbColor);
        painter.drawEllipse(thumbRect);

        const QRect textRect(trackRect.right() + 1 + labelGap, 0, width() - trackRect.width() - labelGap, height());
        painter.setPen(isEnabled() ? QColor("#ecefe8") : QColor("#a5aea7"));
        painter.setFont(font());
        painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, text());
        if (hasFocus()) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(QColor("#2ad7cd"), 1, Qt::DashLine));
            painter.drawRoundedRect(rect().adjusted(0, 0, -1, -1), 4, 4);
        }
    }
};

std::optional<int> placementSideFromDropPoint(const QPoint& dropPos, const QWidget* reference) {
    if (reference == nullptr)
        return std::nullopt;
    const QPoint center = reference->mapToGlobal(reference->rect().center());
    return placementSideFromPoint(dropPos, center);
}

QString localHostDisplayName() {
    const QString hostName = QHostInfo::localHostName().trimmed();
    return hostName.isEmpty() ? QStringLiteral("This computer") : hostName;
}

}  // namespace

MainWindow::MainWindow(QWidget* parent, bool edgeTestOnly)
    : QMainWindow(parent),
      m_daemonManager(new DaemonManager(this)),
      m_controlClient(new DaemonControlClient(this)),
      m_pollTimer(new QTimer(this)),
      m_edgeDetector(new EdgeDetector(this)),
      m_portalDetector(new PortalEdgeDetector(this)) {
    m_edgeTestOnly = edgeTestOnly;
    m_useClipboardPortal = !edgeTestOnly && PortalClipboard::compiledIn() &&
        QGuiApplication::platformName().startsWith(QStringLiteral("wayland"));
    m_portalClipboard = new PortalClipboard(this);
    applyDarkWindowPalette();
    setupUi();
    m_clipboardController = new ClipboardController({
        .send = [this](const QString& command, ClipboardController::Completion complete) {
            if (m_edgeTestOnly) { complete(false, QString()); return; }
            m_controlClient->send(command, static_cast<quint16>(m_daemonManager->controlPort()), 10000,
                [complete = std::move(complete)](DaemonControlReply reply) {
                    complete(reply.transportSucceeded, reply.text);
                });
        },
        .clipboard = m_useClipboardPortal ? m_portalClipboard->access() : qtClipboardAccess(),
    }, this);
    connect(m_clipboardController, &ClipboardController::logMessage, m_logView, &QTextEdit::append);
    connect(m_clipboardController, &ClipboardController::statusMessage, m_clipboardLabel, &QLabel::setText);
    connect(m_portalClipboard, &PortalClipboard::statusChanged, this, [this] {
        m_clipboardPortalButton->setText(m_portalClipboard->approvalPending()
            ? tr("Cancel clipboard approval") : m_portalClipboard->requested()
            ? tr("Disable background clipboard") : tr("Retry clipboard approval"));
        if (m_useClipboardPortal) m_clipboardLabel->setText(m_portalClipboard->status());
        // Start the next permission only after this callback/portal transition
        // completes, rather than opening overlapping desktop dialogs.
        QTimer::singleShot(0, this, &MainWindow::updateAutomaticEdges);
    });
    if (m_useClipboardPortal)
        connect(m_portalClipboard, &PortalClipboard::localChanged,
                m_clipboardController, &ClipboardController::localChanged);
    loadPeerPlacementPreference();
    m_nextHandoffRequest = quint64(QDateTime::currentMSecsSinceEpoch()) * 1000;
    m_handoffLimit.setSingleShot(true);
    m_handoffLimit.setInterval(10000);
    connect(&m_handoffLimit, &QTimer::timeout, this, [this] {
        if (!m_waitingForSwitchAck) return;
        recoverMultiPeerHandoff(tr("Host switch acknowledgement timed out"));
    });
    m_autoResumeTimer.setSingleShot(true);
    m_autoResumeTimer.setInterval(1000);
    connect(&m_autoResumeTimer, &QTimer::timeout, this, &MainWindow::updateAutomaticEdges);
    m_testResumeTimer.setSingleShot(true);
    m_testResumeTimer.setInterval(1000);
    connect(&m_testResumeTimer, &QTimer::timeout, this, [this] {
        if (m_edgeTestOnly && m_continuousEdgeTest->isChecked() && m_portalDetector->isActive())
            m_portalDetector->resume(m_testReturnGuard);
    });
    connect(m_portalDetector, &PortalEdgeDetector::guardReleased, this, [this] {
        if (m_edgeTestOnly && m_continuousEdgeTest->isChecked()) {
            if (m_testEdges != 1 || !m_testReturnGuard) {
                m_portalDetector->cancel(tr("Unexpected return guard; continuous test failed"));
                return;
            }
            m_testReturnGuard = false;
            m_testGuardSeen = true;
            m_logView->append(tr("Continuous test: return guard passed; move inward and cross the edge once more"));
            m_testResumeTimer.start();
            return;
        }
        m_returnGuard = false;
        m_autoResumeTimer.start();
    });
    // The edge-device choice is session-only.
    m_edgeDetector->setPreferredDevice(QString());

    m_pollTimer->setInterval(100);
    connect(m_pollTimer, &QTimer::timeout, this, &MainWindow::onPollStatus);

    connect(m_edgeDetector, &EdgeDetector::edgeTriggered, this, &MainWindow::onEdgeTriggered);
    connect(m_edgeDetector, &EdgeDetector::errorOccurred, this, &MainWindow::onEdgeDetectorError);
    connect(m_edgeDetector, &EdgeDetector::statusMessage, this, &MainWindow::onEdgeDetectorStatus);
    connect(m_portalDetector, &PortalEdgeDetector::edgeTriggered, this, &MainWindow::onEdgeTriggered);
    connect(m_portalDetector, &PortalEdgeDetector::statusMessage, this, [this](const QString& text) {
        m_edgeLabel->setText(text);
        onEdgeDetectorStatus(text);
    });
    connect(m_portalDetector, &PortalEdgeDetector::activeChanged, this, [this](bool active) {
        if (!active) m_testResumeTimer.stop();
        if (!m_edgeTestOnly) {
            if (!active) m_autoBlocked = true; // Denial/loss never creates an automatic request loop.
        } else m_portalArmButton->setText(active ? tr("Cancel portal edge") : tr("Arm portal edge"));
        updateEdgeControlVisibility();
    });
    if (!m_edgeTestOnly && !m_useClipboardPortal)
        connect(QGuiApplication::clipboard(), &QClipboard::dataChanged,
                m_clipboardController, &ClipboardController::localChanged);

    connect(m_daemonManager, &DaemonManager::daemonReachable, this, &MainWindow::onDaemonReachable);
    connect(m_daemonManager, &DaemonManager::daemonStarted, this, &MainWindow::onDaemonStarted);
    connect(m_daemonManager, &DaemonManager::daemonStopped, this, &MainWindow::onDaemonStopped);
    connect(m_daemonManager, &DaemonManager::errorOccurred, this, &MainWindow::onDaemonError);
    connect(m_daemonManager, &DaemonManager::hidDevicesEnumerated, this, &MainWindow::onHidDevicesEnumerated);
    connect(m_daemonManager, &DaemonManager::configuredDevicesEnumerated, this,
            &MainWindow::onConfiguredDevicesEnumerated);
    connect(m_daemonManager, &DaemonManager::deviceCommandFinished, this, &MainWindow::onDeviceCommandFinished);

    configureEdgeBackend();
    for (auto* screen : QGuiApplication::screens())
        connect(screen, &QScreen::geometryChanged, m_portalDetector, [this] {
            pauseAutomaticEdges(tr("Display geometry changed; resume portal edges manually"));
        });
    connect(qGuiApp, &QGuiApplication::screenAdded, m_portalDetector, [this](QScreen* screen) {
        pauseAutomaticEdges(tr("Display added; resume portal edges manually"));
        connect(screen, &QScreen::geometryChanged, m_portalDetector, [this] {
            pauseAutomaticEdges(tr("Display geometry changed; resume portal edges manually"));
        });
    });
    connect(qGuiApp, &QGuiApplication::screenRemoved, m_portalDetector, [this] {
        pauseAutomaticEdges(tr("Display removed; resume portal edges manually"));
    });

    populateInputDeviceCombo();

    refreshHidDevices();

    if (!m_edgeTestOnly) QTimer::singleShot(500, this, [this]() {
        m_daemonManager->ensureDaemonRunning();
        m_pollTimer->start();
        onPollStatus();
    });
    else {
        m_statusLabel->setText(tr("Test mode"));
        m_statusLabel->setToolTip(tr("Edge test only — daemon, host switching and clipboard operations are disabled"));
        m_subtitleLabel->setText(tr("Pointer testing only — host switching is disabled"));
        m_logView->append(tr("Edge-test-only mode: daemon, HID and clipboard operations are disabled."));
        const QVector<QWidget*> controls{m_flowToggleBtn, m_unpairBtn,
                                        m_refreshDevicesBtn, m_daemonToggleBtn, m_flowKeyboardCombo};
        for (auto* control : controls)
            control->setEnabled(false);
    }
}

MainWindow::~MainWindow() {
    for (auto* card : {m_peerCardFrame, m_secondaryPeerCardFrame})
        static_cast<DraggableHostCard*>(card)->setEndCallback({});
    m_portalDetector->cancel();
    if (m_edgeDetector)
        m_edgeDetector->stop();
    m_pollTimer->stop();
}

void MainWindow::setupUi() {
    setWindowTitle(tr("Logi Flow"));
    setMinimumSize(820, 620);
    resize(1040, 900);

    auto* central = new QWidget(this);
    central->setObjectName("root");
    setCentralWidget(central);
    auto* mainLayout = new QVBoxLayout(central);
    mainLayout->setContentsMargins(20, 20, 20, 12);
    mainLayout->setSpacing(18);

    auto* topBar = new QHBoxLayout;
    topBar->setSpacing(16);
    auto* titleColumn = new QVBoxLayout;
    titleColumn->setSpacing(2);
    m_titleLabel = new QLabel(tr("Logi Flow"));
    m_titleLabel->setObjectName("pageTitle");
    m_subtitleLabel = new QLabel(tr("Your computers, connected."));
    m_subtitleLabel->setObjectName("pageSubtitle");
    titleColumn->addWidget(m_titleLabel);
    titleColumn->addWidget(m_subtitleLabel);
    topBar->addLayout(titleColumn);
    topBar->addStretch();

    m_statusLabel = new QLabel(tr("Connecting to local service…"));
    m_statusLabel->setObjectName("statusPill");
    m_statusLabel->setTextFormat(Qt::PlainText);
    topBar->addWidget(m_statusLabel, 0, Qt::AlignVCenter);

    m_flowToggleBtn = new ToggleSwitch(tr("Flow"));
    m_flowToggleBtn->setObjectName("flowToggle");
    m_flowToggleBtn->setToolTip(tr("Enable Flow and automatic screen-edge switching. "
        "Portal edges require desktop approval. Use Resume screen edges if detection pauses."));
    connect(m_flowToggleBtn, &QCheckBox::clicked, this, [this](bool checked) {
        if (checked)
            onEnable();
        else
            onDisable();
    });
    topBar->addWidget(m_flowToggleBtn, 0, Qt::AlignVCenter);

    m_settingsButton = new QPushButton;
    m_settingsButton->setObjectName("settingsButton");
    m_settingsButton->setIcon(settingsIcon());
    m_settingsButton->setIconSize(QSize(22, 22));
    m_settingsButton->setFixedSize(42, 42);
    m_settingsButton->setAccessibleName(tr("Settings"));
    m_settingsButton->setToolTip(tr("Settings (Ctrl+,)"));
    m_settingsButton->setShortcut(QKeySequence(QStringLiteral("Ctrl+,"), QKeySequence::PortableText));
    connect(m_settingsButton, &QPushButton::clicked, this, &MainWindow::openSettings);
    topBar->addWidget(m_settingsButton, 0, Qt::AlignVCenter);
    mainLayout->addLayout(topBar);

    auto* scroll = new QScrollArea;
    scroll->setObjectName("contentScroll");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget;
    content->setObjectName("scrollContent");
    auto* contentColumn = new QVBoxLayout(content);
    contentColumn->setContentsMargins(0, 0, 6, 0);
    contentColumn->setSpacing(14);
    scroll->setWidget(content);

    auto* summaryBand = new QFrame;
    summaryBand->setObjectName("summaryBand");
    auto* summaryLayout = new QGridLayout(summaryBand);
    summaryLayout->setContentsMargins(20, 18, 20, 18);
    summaryLayout->setHorizontalSpacing(18);
    summaryLayout->setVerticalSpacing(10);

    m_connectedLabel = new QLabel(tr("Flow state"));
    m_connectedLabel->setObjectName("connectionTitle");
    m_connectedLabel->setTextFormat(Qt::PlainText);
    m_connectedLabel->setWordWrap(true);
    summaryLayout->addWidget(m_connectedLabel, 0, 0);
    m_flowChannelLabel = new QLabel(tr("Channel"));
    m_flowChannelLabel->setObjectName("channelPill");
    summaryLayout->addWidget(m_flowChannelLabel, 0, 1, Qt::AlignRight | Qt::AlignTop);

    m_advertisingLabel = new QLabel(tr("Advertising"));
    m_advertisingLabel->setObjectName("metricMeta");
    m_enabledLabel = new QLabel(tr("Flow enabled"));
    m_enabledLabel->setObjectName("metricMeta");
    m_enabledLabel->setWordWrap(true);
    summaryLayout->addWidget(m_enabledLabel, 1, 0, 1, 2);
    m_sessionFramesLabel = new QLabel(tr("Frames"));
    m_sessionFramesLabel->setObjectName("metricMeta");
    auto* edgeCaption = new QLabel(tr("SCREEN EDGES"));
    edgeCaption->setObjectName("eyebrow");
    summaryLayout->addWidget(edgeCaption, 2, 0, 1, 2);
    m_edgeLabel = new QLabel(tr("Edge detection"));
    m_edgeLabel->setObjectName("edgeStatus");
    m_edgeLabel->setTextFormat(Qt::PlainText);
    m_edgeLabel->setWordWrap(true);
    summaryLayout->addWidget(m_edgeLabel, 3, 0, 1, 2);
    m_retryEdgesButton = new QPushButton(tr("Resume screen edges"));
    m_retryEdgesButton->setObjectName("resumeScreenEdges");
    m_retryEdgesButton->hide();
    summaryLayout->addWidget(m_retryEdgesButton, 3, 2, Qt::AlignRight);
    connect(m_retryEdgesButton, &QPushButton::clicked, this, &MainWindow::retryAutomaticEdges);
    m_clipboardLabel = new QLabel(tr("Clipboard"));
    m_clipboardLabel->setObjectName("metricMeta");
    summaryLayout->addWidget(m_clipboardLabel, 4, 0);
    summaryLayout->addWidget(m_advertisingLabel, 4, 1, Qt::AlignRight);
    m_clipboardLabel->setWordWrap(true);
    m_clipboardLabel->setTextFormat(Qt::PlainText);
    m_clipboardPortalButton = new QPushButton(tr("Enable clipboard now"));
    m_clipboardPortalButton->setObjectName("clipboardPortalButton");
    m_clipboardPortalButton->setVisible(m_useClipboardPortal);
    m_clipboardPortalButton->setToolTip(tr("Separate clipboard approval only. No screen, keyboard or pointer control. "
                                         "GNOME may label the consent dialog Remote Desktop."));
    connect(m_clipboardPortalButton, &QPushButton::clicked, this, [this] {
        if (!m_useClipboardPortal || m_edgeTestOnly || m_portalDetector->approvalPending()) return;
        m_clipboardStartup.manualAction();
        if (m_portalClipboard->requested()) m_portalClipboard->stop();
        else m_portalClipboard->start();
    });
    summaryLayout->setColumnStretch(0, 1);
    contentColumn->addWidget(summaryBand);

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
    edgeLayout->addLayout(settingsHeading);
    auto* edges = new QHBoxLayout;
    edges->setSpacing(12);
    auto* edgeTitle = new QLabel(tr("Screen edges"));
    edgeTitle->setObjectName("fieldLabel");
    edgeTitle->setMinimumWidth(112);
    edges->addWidget(edgeTitle);
    m_edgeBackendCombo = new DarkComboBox;
    m_edgeBackendCombo->setObjectName("edgeBackendPicker");
    m_edgeBackendCombo->setAccessibleName(tr("Screen edge detection backend"));
    m_edgeBackendCombo->setMinimumHeight(40);
    m_edgeBackendCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_edgeBackendCombo->addItem(tr("Portal (desktop consent)"), QStringLiteral("portal"));
    m_edgeBackendCombo->addItem(tr("Evdev (confirmed X11 cursor)"), QStringLiteral("evdev"));
    const bool wayland = QGuiApplication::platformName().startsWith("wayland")
        || qEnvironmentVariable("XDG_SESSION_TYPE").compare("wayland", Qt::CaseInsensitive) == 0;
    m_edgeBackendCombo->setCurrentIndex(wayland ? 0 : 1);
    connect(m_edgeBackendCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this] { configureEdgeBackend(); });
    m_portalArmButton = new QPushButton(tr("Arm portal edge"));
    m_portalArmButton->setObjectName("ghostButton");
    m_portalArmButton->setMinimumHeight(40);
    m_portalArmButton->setMinimumWidth(210);
    connect(m_portalArmButton, &QPushButton::clicked, this, [this] {
        if (!m_edgeTestOnly) return; // Normal mode has only the main Flow toggle.
        if (m_edgeTestOnly && m_continuousEdgeTest->isChecked()) {
            if (m_portalDetector->isActive()) m_portalDetector->cancel();
            else {
                m_testEdges = 0;
                m_testReturnGuard = false;
                m_testGuardSeen = false;
                m_portalDetector->start(resolvedPeerPlacementSide().value_or(EdgeDetector::Right), true);
            }
            return;
        }
        if (m_portalDetector->isActive()) m_portalDetector->cancel();
        else m_portalDetector->start(resolvedPeerPlacementSide().value_or(EdgeDetector::Right));
    });
    edges->addWidget(m_edgeBackendCombo, 1);
    edges->addWidget(m_portalArmButton);
    edgeLayout->addLayout(edges);
    m_continuousEdgeTest = new ToggleSwitch(tr("Test continuous portal cycles (no switching)"));
    m_continuousEdgeTest->setObjectName("continuousPortalTest");
    m_continuousEdgeTest->setVisible(m_edgeTestOnly);
    connect(m_continuousEdgeTest, &QCheckBox::clicked, this, [this] {
        m_testResumeTimer.stop();
        m_portalDetector->cancel(tr("Portal test mode changed; press Arm when ready"));
    });
    edgeLayout->addWidget(m_continuousEdgeTest);

    auto* inputDeviceRow = new QHBoxLayout;
    inputDeviceRow->setSpacing(8);
    inputDeviceRow->setContentsMargins(0, 0, 0, 0);
    auto* inputDeviceLabel = new QLabel(tr("Mouse"));
    inputDeviceLabel->setObjectName("fieldLabel");
    inputDeviceLabel->setMinimumWidth(112);
    m_inputDeviceCombo = new DarkComboBox;
    m_inputDeviceCombo->setObjectName("devicePicker");
    m_inputDeviceCombo->setAccessibleName(tr("Flow mouse"));
    m_inputDeviceCombo->setMinimumContentsLength(12);
    m_inputDeviceCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_inputDeviceCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_inputDeviceCombo->addItem(tr("Auto (probe)"), QString());
    connect(m_inputDeviceCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            &MainWindow::onInputDeviceChanged);
    inputDeviceRow->addWidget(inputDeviceLabel);
    inputDeviceRow->addWidget(m_inputDeviceCombo, 1);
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
    m_flowKeyboardCombo = new DarkComboBox;
    m_flowKeyboardCombo->setObjectName("devicePicker");
    m_flowKeyboardCombo->setAccessibleName(tr("Linked keyboard"));
    m_flowKeyboardCombo->setMinimumContentsLength(12);
    m_flowKeyboardCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_flowKeyboardCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_flowKeyboardCombo->addItem(tr("Not configured"), QString());
    connect(m_flowKeyboardCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            &MainWindow::onFlowKeyboardChanged);
    flowDeviceLayout->addWidget(flowKeyboardLabel);
    flowDeviceLayout->addWidget(m_flowKeyboardCombo, 1);

    m_refreshDevicesBtn = new QPushButton(tr("Rescan devices"));
    m_refreshDevicesBtn->setObjectName("ghostButton");
    connect(m_refreshDevicesBtn, &QPushButton::clicked, this, [this]() {
        refreshHidDevices();
        m_logView->append(
            QString("[%1] Rescanning HID devices...").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
    });
    settingsHeading->addWidget(m_refreshDevicesBtn);

    edgeLayout->addWidget(flowDeviceBand);

    auto* clipboardBand = new QFrame;
    clipboardBand->setObjectName("clipboardSettings");
    clipboardBand->setVisible(m_useClipboardPortal);
    auto* clipboardLayout = new QVBoxLayout(clipboardBand);
    clipboardLayout->setContentsMargins(0, 8, 0, 0);
    m_clipboardStartupCheck = new QCheckBox(tr("Set up clipboard sharing at startup"));
    m_clipboardStartupCheck->setObjectName("clipboardStartup");
    m_clipboardStartupCheck->setChecked(QSettings().value("clipboard/setupAtStartup", true).toBool());
    m_clipboardStartupCheck->setToolTip(tr("Request clipboard approval once when Flow is on. "
        "Turning this off prevents future automatic requests; Disable ends the current clipboard session."));
    connect(m_clipboardStartupCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_edgeTestOnly) return;
        QSettings().setValue("clipboard/setupAtStartup", checked);
        updateAutomaticEdges();
    });
    auto* clipboardHint = new QLabel(tr("Startup sets up clipboard sharing, then screen edges. GNOME may show "
        "two separate approval dialogs. Denial or permission loss never retries automatically."));
    clipboardHint->setObjectName("metricMeta");
    clipboardHint->setWordWrap(true);
    clipboardLayout->addWidget(m_clipboardStartupCheck);
    clipboardLayout->addWidget(clipboardHint);
    clipboardLayout->addWidget(m_clipboardPortalButton);
    edgeLayout->addWidget(clipboardBand);

    auto* daemonBand = new QFrame;
    daemonBand->setObjectName("serviceRow");
    auto* daemonLayout = new QHBoxLayout(daemonBand);
    daemonLayout->setContentsMargins(0, 8, 0, 0);
    daemonLayout->setSpacing(10);
    auto* daemonLabel = new QLabel(tr("Local service"));
    daemonLabel->setObjectName("metricMeta");
    daemonLabel->setMinimumWidth(112);
    m_daemonStatusLabel = new QLabel(tr("Checking..."));
    m_daemonStatusLabel->setObjectName("metricMeta");
    m_daemonToggleBtn = new QPushButton(tr("Start"));
    m_daemonToggleBtn->setObjectName("ghostButton");
    connect(m_daemonToggleBtn, &QPushButton::clicked, this, [this]() {
        if (m_edgeTestOnly) return;
        if (m_daemonManager->ownsDaemon()) {
            m_daemonManager->stopDaemon();
        } else {
            m_daemonManager->ensureDaemonRunning();
        }
    });
    daemonLayout->addWidget(daemonLabel);
    daemonLayout->addWidget(m_daemonStatusLabel, 1);
    daemonLayout->addWidget(m_daemonToggleBtn);
    edgeLayout->addWidget(daemonBand);

    m_settingsWindow = new QDialog(this);
    m_settingsWindow->setObjectName("settingsWindow");
    m_settingsWindow->setWindowTitle(tr("Settings — Logi Flow"));
    m_settingsWindow->setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    m_settingsWindow->setModal(false);
    m_settingsWindow->setMinimumSize(m_edgeTestOnly ? 760 : 540, 360);
    m_settingsWindow->resize(760, 520);
    auto* settingsLayout = new QVBoxLayout(m_settingsWindow);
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
    connect(settingsDone, &QPushButton::clicked, m_settingsWindow, &QDialog::accept);
    settingsFooter->addWidget(settingsDone);
    settingsLayout->addLayout(settingsFooter);
    for (auto* button : edgePanel->findChildren<QPushButton*>()) button->setAutoDefault(false);

    auto* flowCanvas = new QFrame;
    flowCanvas->setObjectName("flowCanvas");
    auto* flowCanvasLayout = new QVBoxLayout(flowCanvas);
    flowCanvasLayout->setContentsMargins(20, 18, 20, 18);
    flowCanvasLayout->setSpacing(14);

    auto* flowHeading = new QLabel(tr("Your computers"));
    flowHeading->setObjectName("sectionTitle");
    flowCanvasLayout->addWidget(flowHeading, 0, Qt::AlignLeft);
    m_placementLabel = new QLabel(tr("Drag the peer card to choose a switching edge."));
    m_placementLabel->setObjectName("metricMeta");
    m_placementLabel->setWordWrap(true);
    flowCanvasLayout->addWidget(m_placementLabel);

    auto* hostRow = new QHBoxLayout;
    hostRow->setSpacing(22);

    auto makeHostCard = [&](const QString& accentObjectName, QLabel** titleOut, QLabel** detailOut, QLabel** stateOut,
                            bool draggable) {
        auto* card = draggable ? static_cast<QFrame*>(new DraggableHostCard) : new QFrame;
        card->setObjectName(accentObjectName);
        card->setMinimumSize(200, 156);
        card->setMaximumWidth(340);
        card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto* cardLayout = new QVBoxLayout(card);
        cardLayout->setContentsMargins(14, 12, 14, 16);
        cardLayout->setSpacing(8);
        auto* role = new QLabel(accentObjectName == "hostCardAccent" ? tr("THIS COMPUTER")
                                : draggable ? tr("FLOW PEER") : tr("SAVED PEER"));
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
        *titleOut = title;
        *detailOut = detail;
        *stateOut = state;
        return card;
    };

    m_peerCardFrame =
        makeHostCard("peerCardMuted", &m_peerCardTitleLabel, &m_peerCardDetailLabel, &m_peerCardStateLabel, true);
    m_secondaryPeerCardFrame = makeHostCard("peerCardMuted", &m_secondaryPeerCardTitleLabel,
                                            &m_secondaryPeerCardDetailLabel, &m_secondaryPeerCardStateLabel, true);
    m_secondaryPeerCardFrame->hide();
    for (auto* frame : {m_peerCardFrame, m_secondaryPeerCardFrame}) {
        auto* draggablePeerCard = static_cast<DraggableHostCard*>(frame);
        draggablePeerCard->setToolTip(tr("Drag around This computer to choose the Flow trigger edge"));
        draggablePeerCard->setFocusPolicy(Qt::StrongFocus);
        draggablePeerCard->setAccessibleName(tr("Peer placement and controls"));
        draggablePeerCard->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(draggablePeerCard, &QWidget::customContextMenuRequested, this,
                [this, draggablePeerCard](const QPoint& pos) {
                    const auto id = draggablePeerCard->property("peerId").toString();
                    const auto* peer = m_statusModel.status().findPeer(id);
                    const auto connection = peer ? peer->connection : QString();
                    QMenu menu(this);
                    const bool enabled = peer ? peer->enabled : m_statusModel.status().peerEnabled;
                    QAction* togglePeerAction = menu.addAction(enabled ? tr("Disable peer") : tr("Enable peer"));
                    togglePeerAction->setEnabled(m_statusModel.status().daemonAvailable &&
                        (m_statusModel.status().multiPeer() ? peer != nullptr :
                         draggablePeerCard == m_peerCardFrame && m_statusModel.status().protocolVersion < 2 &&
                         m_statusModel.status().peers.size() <= 1));
                    auto* placementMenu = menu.addMenu(tr("Switching edge"));
                    placementMenu->setEnabled(m_statusModel.status().multiPeer() ? peer != nullptr :
                                              draggablePeerCard == m_peerCardFrame);
                    QMap<QAction*, int> placements;
                    const QStringList names{tr("Left"), tr("Right"), tr("Top"), tr("Bottom")};
                    for (int side = 0; side < 4; ++side)
                        placements.insert(placementMenu->addAction(names[side]), side);
                    auto* unassigned = placementMenu->addAction(tr("Unassigned"));
                    auto* remove = menu.addAction(tr("Remove this computer from Flow"));
                    remove->setEnabled(peer && peer->paired && m_statusModel.status().daemonAvailable &&
                        !m_statusModel.status().removalPending && (!peer->connected || !connection.isEmpty()));
                    remove->setToolTip(tr("Remove this computer using native Flow Settings. "
                        "An offline computer may retain its old settings; remote application is not confirmed."));
                    const QAction* chosen = menu.exec(draggablePeerCard->mapToGlobal(pos));
                    if (chosen == togglePeerAction) {
                        if (m_statusModel.status().multiPeer())
                            peerCommand(enabled ? "peer-disable" : "peer-enable", id);
                        else if (draggablePeerCard == m_peerCardFrame)
                            enabled ? onPeerDisable() : onPeerEnable();
                    } else if (placements.contains(const_cast<QAction*>(chosen)) || chosen == unassigned) {
                        const auto side = chosen == unassigned ? std::optional<int>{}
                            : std::optional(placements.value(const_cast<QAction*>(chosen)));
                        if (m_statusModel.status().multiPeer()) applyPeerPlacementFor(id, side, true);
                        else if (draggablePeerCard == m_peerCardFrame) applyPeerPlacement(side, true);
                    } else if (chosen == remove) {
                        const auto* current = m_statusModel.status().findPeer(id);
                        if (current && current->connection == connection)
                            peerCommand("unpair", id);
                    }
                });
        draggablePeerCard->setPressCallback([this, draggablePeerCard](const QPoint& pressPos) {
            if (!m_statusModel.status().multiPeer()) return;
            m_dragPeerId = draggablePeerCard->property("peerId").toString();
            m_dragGrabOffset = pressPos - draggablePeerCard->mapToGlobal(QPoint());
            m_peerPlacementNotice.clear();
        });
        draggablePeerCard->setPreviewCallback([this, draggablePeerCard](const QPoint& dropPos) {
            if (m_statusModel.status().multiPeer()) {
                const auto* peer = m_statusModel.status().findPeer(m_dragPeerId);
                if (!peer || draggablePeerCard->property("peerId").toString() != m_dragPeerId) return;
                if (!m_dragGhostLabel) {
                    m_dragGhostLabel = new QLabel(centralWidget());
                    m_dragGhostLabel->setAlignment(Qt::AlignCenter);
                    m_dragGhostLabel->setWordWrap(true);
                    m_dragGhostLabel->setTextFormat(Qt::PlainText);
                    m_dragGhostLabel->setAttribute(Qt::WA_TransparentForMouseEvents);
                    m_dragGhostLabel->setStyleSheet("background:#173731; color:#effaf6; border:2px solid #2ad7cd; border-radius:10px;");
                }
                m_dragGhostLabel->setText(peer->hostName);
                m_dragGhostLabel->resize(draggablePeerCard->size());
                const QRect local(centralWidget()->mapFromGlobal(m_localCardFrame->mapToGlobal(QPoint())),
                                  m_localCardFrame->size());
                const auto placement = peerDragPlacement(local, draggablePeerCard->size(),
                    centralWidget()->mapFromGlobal(dropPos) - m_dragGrabOffset,
                    placementSideFromDropPoint(dropPos, m_localCardFrame).value_or(EdgeDetector::Right));
                m_dragGhostLabel->move(placement.topLeft);
                m_dragGhostLabel->show();
                m_dragGhostLabel->raise();
                m_placementLabel->setText(tr("Release to assign %1 edge")
                    .arg(serializePeerPlacement(placementSideFromDropPoint(dropPos, m_localCardFrame))));
            } else if (draggablePeerCard == m_peerCardFrame) updatePeerDragFeedback(dropPos);
        });
        draggablePeerCard->setDropCallback([this, draggablePeerCard](const QPoint& dropPos) {
            if (m_statusModel.status().multiPeer()) {
                if (draggablePeerCard->property("peerId").toString() == m_dragPeerId)
                    applyPeerPlacementFor(m_dragPeerId,
                                          placementSideFromDropPoint(dropPos, m_localCardFrame), true);
            }
            else if (draggablePeerCard == m_peerCardFrame)
                applyPeerPlacement(placementSideFromDropPoint(dropPos, m_localCardFrame), true);
        });
        draggablePeerCard->setEndCallback([this]() {
            m_dragPeerId.clear();
            if (m_dragGhostLabel) m_dragGhostLabel->hide();
            if (m_statusModel.status().multiPeer()) updateMultiPeerPlacementHint();
            else endPeerDragFeedback();
        });
    }
    m_peerCardsContainer = new QFrame;
    m_peerCardsContainer->setMaximumWidth(340);
    m_peerCardsLayout = new QBoxLayout(QBoxLayout::TopToBottom);
    m_peerCardsLayout->setContentsMargins(0, 0, 0, 0);
    m_peerCardsLayout->setSpacing(18);
    m_peerCardsContainer->setLayout(m_peerCardsLayout);
    m_peerCardsLayout->addWidget(m_peerCardFrame);
    m_peerCardsLayout->addWidget(m_secondaryPeerCardFrame);

    m_connectionWidget = new QFrame;
    m_connectionWidget->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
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
    m_advertiseBtn->setFixedHeight(36);
    connect(m_advertiseBtn, &QPushButton::clicked, this, &MainWindow::onAdvertise);
    m_connectionBridgeLayout->addWidget(m_advertiseBtn, 0, Qt::AlignCenter);

    m_unpairBtn = new QPushButton;
    m_unpairBtn->setObjectName("disconnectButton");
    m_unpairBtn->setText(tr("Unpair"));
    m_unpairBtn->setAccessibleName(tr("Remove peer pairing"));
    m_unpairBtn->setToolTip(tr("Remove pairing"));
    m_unpairBtn->setMinimumSize(76, 36);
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
    m_topologyClusterLayout->addWidget(m_peerCardsContainer, 1);
    m_topologyClusterLayout->addWidget(m_connectionWidget);
    m_topologyClusterLayout->addWidget(m_localCardFrame, 1);
    hostRow->addLayout(m_topologyClusterLayout, 1);
    m_multiPeerLayout = new QGridLayout;
    m_multiPeerLayout->setSpacing(12);
    hostRow->addLayout(m_multiPeerLayout, 1);
    flowCanvasLayout->addLayout(hostRow);
    contentColumn->addWidget(flowCanvas);

    auto* logPanel = new QFrame;
    logPanel->setObjectName("logPanel");
    auto* logLayout = new QVBoxLayout(logPanel);
    logLayout->setContentsMargins(20, 18, 20, 18);
    logLayout->setSpacing(12);
    auto* logHeading = new QHBoxLayout;
    auto* logTitle = new QLabel(tr("Activity"));
    logTitle->setObjectName("sectionTitle");
    logHeading->addWidget(logTitle);
    logHeading->addStretch();
    logHeading->addWidget(m_sessionFramesLabel);
    auto* clearLog = new QPushButton(tr("Clear"));
    clearLog->setObjectName("clearActivity");
    clearLog->setToolTip(tr("Clear this view only; saved diagnostic files are not deleted"));
    logHeading->addWidget(clearLog);
    logLayout->addLayout(logHeading);
    m_logView = new QTextEdit;
    m_logView->setReadOnly(true);
    m_logView->setObjectName("logView");
    m_logView->setAccessibleName(tr("Flow activity log"));
    m_logView->setMinimumHeight(130);
    m_logView->document()->setMaximumBlockCount(1000);
    connect(clearLog, &QPushButton::clicked, m_logView, &QTextEdit::clear);
    logLayout->addWidget(m_logView, 1);
    contentColumn->addWidget(logPanel, 1);

    mainLayout->addWidget(scroll, 1);

    central->setStyleSheet(
        "#root, #scrollContent, #settingsWindow { background: #12171b; color: #edf2f5; }"
        "QLabel { color: #edf2f5; }"
        "QScrollArea { background: transparent; border: none; }"
        "QScrollBar:vertical { background: #12171b; width: 10px; margin: 2px; }"
        "QScrollBar::handle:vertical { background: #4d5c63; border-radius: 3px; min-height: 30px; }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }"
        "QCheckBox { color: #ecefe8; font-size: 14px; spacing: 10px; }"
        "QCheckBox:disabled { color: #a5aea7; }"
        "QComboBox { background: #202523; color: #f1f4ee; border: 1px solid #58635c; "
        "border-radius: 8px; padding: 8px 36px 8px 12px; font-size: 14px; min-height: 22px; }"
        "QComboBox:hover { border-color: #8b9b91; }"
        "QComboBox:focus { border: 1px solid #2ad7cd; }"
        "QComboBox:disabled { background: #1b1f1d; color: #a5aea7; border-color: #424c45; }"
        "QComboBox::drop-down { width: 28px; border-left: 1px solid #58635c; }"
        "QComboBox::down-arrow { image: none; }"
        "QComboBox QAbstractItemView { background: #202523; color: #f1f4ee; "
        "selection-background-color: #14d7cf; selection-color: #091313; border: 1px solid #69736d; }"
        "QToolTip { background: #232825; color: #f1f4ee; border: 1px solid #69736d; padding: 6px; }"
        "#pageTitle { font-size: 28px; font-weight: 700; color: #fbfbf8; }"
        "#pageSubtitle { font-size: 13px; color: #b1bec6; }"
        "#statusPill { background: #222423; border: 1px solid #2e3130; border-radius: 16px; "
        "padding: 8px 14px; color: #d5d8d1; font-weight: 600; }"
        "#flowToggle { color: #ecefe8; font-weight: 700; }"
        "QPushButton { min-height: 22px; border-radius: 8px; padding: 8px 14px; border: 1px solid #50616a; "
        "background: #242d32; color: #edf2f5; font-weight: 600; }"
        "QPushButton:hover { background: #303d43; border-color: #8b9da5; }"
        "QPushButton:focus { border-color: #2ad7cd; }"
        "QPushButton:disabled { color: #a5aea7; background: #1b2226; border-color: #3c484f; }"
        "#settingsButton { padding: 8px; }"
        "#ghostButton { border-radius: 8px; padding: 8px 14px; border: 1px solid #50616a; "
        "background: #1d1f1f; color: #ecefe8; font-weight: 600; }"
        "#ghostButton:hover { background: #232626; }"
        "#ghostButton:focus { border-color: #2ad7cd; }"
        "#ghostButton:disabled { background: #1b1f1d; color: #a5aea7; border-color: #424c45; }"
        "#accentButton { border-radius: 14px; padding: 10px 18px; border: none; "
        "background: #14d7cf; color: #081312; font-weight: 700; }"
        "#accentButton:hover { background: #1ce4dc; }"
        "#connectionButton { border-radius: 8px; border: 1px solid #2ad7cd; background: #163332; color: #9ff4ed; "
        "font-size: 13px; font-weight: 700; padding: 6px 12px; min-width: 92px; }"
        "#connectionButton:hover { background: #1b403f; }"
        "#disconnectButton { border-radius: 8px; border: 1px solid #72575a; background: #292226; color: #f0c5c8; "
        "font-size: 12px; font-weight: 600; padding: 6px 10px; }"
        "#disconnectButton:hover { border-color: #df9b9e; color: #ffe0e2; background: #42292f; }"
        "#disconnectButton:disabled { color: #777d79; border-color: #2d3130; background: #171919; }"
        "#summaryBand, #flowCanvas, #logPanel, #edgeControls { background: #1b2226; border: 1px solid #364249; border-radius: 12px; }"
        "#settingsRow, #serviceRow { background: transparent; border: none; }"
        "#sectionTitle { font-size: 17px; font-weight: 700; color: #f7f7f4; }"
        "#connectionTitle { font-size: 22px; font-weight: 700; color: #f4f8f9; }"
        "#channelPill { color: #bdebe4; background: #233936; border: 1px solid #44655d; "
        "border-radius: 6px; padding: 5px 9px; font-size: 12px; }"
        "#eyebrow { color: #b0c5cd; font-size: 10px; font-weight: 700; }"
        "#edgeStatus { color: #e4eeef; font-size: 14px; }"
        "#fieldLabel { color: #c3ced3; font-size: 14px; font-weight: 600; }"
        "#metricValue { font-size: 17px; font-weight: 700; color: #fcfcfa; }"
        "#metricMeta { font-size: 12px; color: #b1bec6; }"
        "#peerCardMuted, #hostCardAccent { border-radius: 10px; }"
        "#peerCardMuted { background: #171d21; color: #f6f6f4; border: 1px solid #53616b; }"
        "#peerCardMuted[dragging=\"true\"] { background: #0f1414; border: 2px solid #2ad7cd; }"
        "#hostCardAccent { background: #173731; color: #effaf6; border: 1px solid #4c9c8c; }"
        "#peerCardMuted #hostCardTitle, #peerCardMuted #hostCardState { color: #f6f6f4; }"
        "#hostCardAccent #hostCardTitle, #hostCardAccent #hostCardState { color: #effaf6; }"
        "#hostCardRole { color: #afc0c9; font-size: 10px; font-weight: 700; }"
        "#hostCardAccent #hostCardRole { color: #a4e7d9; }"
        "#hostCardTitle { font-size: 16px; font-weight: 700; }"
        "#hostCardDetail { font-size: 12px; font-weight: 500; color: rgba(255,255,255,0.72); min-height: 0px; }"
        "#hostCardAccent #hostCardDetail { color: #bde4db; }"
        "#hostCardState { border: 1px solid rgba(255,255,255,0.75); border-radius: 2px; padding: 4px 8px; "
        "font-size: 11px; font-weight: 700; min-width: 92px; }"
        "#hostCardAccent #hostCardState { border-color: #60968a; }"
        "#connectionLine { background: #d6d8d4; border: none; }"
        "#logView { background: #111313; border: 1px solid #232625; border-radius: 8px; color: #d6dbd3; "
        "padding: 10px; font-family: 'SF Mono', 'Monospace'; font-size: 12px; }"
        "QMenu { background: #20292e; color: #edf2f5; border: 1px solid #50616a; padding: 6px; }"
        "QMenu::item { padding: 8px 20px; }"
        "QMenu::item:selected { background: #234c46; color: #eafff9; }");

    m_settingsWindow->setStyleSheet(central->styleSheet());
    for (auto* button : findChildren<QPushButton*>())
        button->setCursor(Qt::PointingHandCursor);
    for (auto* toggle : findChildren<QCheckBox*>())
        toggle->setCursor(Qt::PointingHandCursor);

    statusBar()->setStyleSheet("QStatusBar { background: #12171b; color: #b1bec6; font-size: 12px; }");
    statusBar()->showMessage(tr("Polling daemon on 127.0.0.1:59900..."));
}

void MainWindow::openSettings() {
    m_settingsWindow->show();
    m_settingsWindow->raise();
    m_settingsWindow->activateWindow();
}

void MainWindow::sendControlCommand(const QString& command) {
    if (m_edgeTestOnly) {
        m_logView->append(tr("Control request suppressed: edge-test-only mode"));
        return;
    }
    // Avoid competing status requests while a device update is applied.
    const bool isDeviceCommand = command.trimmed().startsWith("device");
    if (isDeviceCommand && m_pollTimer)
        m_pollTimer->stop();

    const bool isStatus = command.trimmed().startsWith("status");
    const int timeoutMs = isStatus ? 3000 : 10000;
    m_controlClient->send(command, static_cast<quint16>(m_daemonManager->controlPort()), timeoutMs,
        [this, isDeviceCommand](DaemonControlReply reply) {
        const auto& cmd = reply.command;
        const bool isStatus = cmd.trimmed().startsWith("status");
        const auto& response = reply.text;
        const bool valid = reply.transportSucceeded;
        if (isStatus)
            m_statusPollInFlight = false;
        if (valid) {
            handleControlResponse(cmd, response);
        }
        if (!valid && isStatus) {
            handleDaemonStatusLoss(false);
        }
        if (!valid && !isStatus)
            m_logView->append(cmd.startsWith("clipboard") ? tr("Clipboard control request failed")
                                                          : tr("Daemon control request failed"));
        if (!valid && cmd.trimmed().startsWith("switch") && matchesHandoffCommand(cmd)) {
            if (m_handoff) recoverMultiPeerHandoff(tr("Host switch control failed"));
            else pauseAutomaticEdges(tr("Host switch control failed; resume manually"));
        }
        if (!valid && cmd.trimmed().startsWith("service-enable")) {
            m_flowEnableInFlight = false;
            pauseAutomaticEdges(tr("Flow enable failed; turn Flow off/on to retry"));
        }
        if (isDeviceCommand && m_pollTimer && !m_pollTimer->isActive())
            m_pollTimer->start();
    });
}

void MainWindow::handleControlResponse(const QString& command, const QString& response) {
    const bool isStatus = command.trimmed().startsWith("status");
    if (isStatus)
        m_statusPollInFlight = false;

    std::optional<DaemonStatus> parsedStatus;
    if (isStatus)
        parsedStatus = parseDaemonStatus(response);
    if (parsedStatus) {
        const auto oldDaemon = m_statusModel.status().daemonInstance;
        const bool wasMultiPeer = m_statusModel.status().multiPeer();
        const auto previousIdentity = m_statusModel.hasStatus() ? m_statusModel.peerSessionIdentity() : QString();
        const auto previousPeer = m_statusModel.primaryPeer();
        const bool hadReadyPeer = m_statusModel.hasStatus() && m_statusModel.status().ready && m_statusModel.status().paired;
        const bool wasOperational = hadReadyPeer && m_statusModel.status().connected &&
            m_statusModel.status().flowEnabled && m_statusModel.status().peerEnabled;
        const auto previousMouse = m_statusModel.status().localMouse;
        const auto events = m_statusModel.accept(std::move(*parsedStatus));
        const auto& status = m_statusModel.status();
        const bool legacySingleton = !status.multiPeer() && status.protocolVersion < 2 && status.peers.size() <= 1;
        m_clipboardController->setMultiPeerMode(status.protocolVersion >= 2 || status.peers.size() > 1);
        if (status.multiPeer()) syncPeerPlacements();
        if (!m_edgeTestOnly && previousMouse != m_statusModel.status().localMouse) {
            const auto mouse = m_statusModel.status().localMouse;
            qInfo().noquote() << "Automatic mouse observation:" << QDateTime::currentDateTime().toString("HH:mm:ss.zzz")
                             << (mouse == true ? "local" : mouse == false ? "remote" : "unavailable");
        }
        if (!status.multiPeer() && previousPeer.hasIdentity() && previousIdentity != m_statusModel.peerSessionIdentity() &&
            (hadReadyPeer || m_autoAway || m_autoReturning || !previousPeer.sameIdentity(m_statusModel.primaryPeer())) &&
            (hadReadyPeer || m_portalDetector->isActive() || m_autoAway))
            pauseAutomaticEdges(tr("Flow peer/session changed; resume automatic edges manually"));
        if (!status.multiPeer() && wasOperational && m_pendingEnabledState != true &&
            (!status.connected || !status.ready || !status.paired || !status.flowEnabled || !status.peerEnabled))
            pauseAutomaticEdges(tr("Flow no longer ready; automatic edges paused"));
        if (legacySingleton && status.flow.move) {
            m_peerPlacementDirection = status.flow.move->direction == EdgeDetector::Reverse ? EdgeDetector::Forward
                                                                                          : EdgeDetector::Reverse;
        }
        if (legacySingleton && !wasMultiPeer && events.move)
            positionCursorFromPeerFlow(static_cast<int>(events.move->direction), events.move->position);
        if (legacySingleton && !wasMultiPeer && events.acknowledgement && m_waitingForSwitchAck) {
            m_waitingForSwitchAck = false;
            m_logView->append(QString("[%1] Flow switch acknowledged by peer")
                                 .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        }
        if (status.multiPeer()) {
            if ((wasMultiPeer && oldDaemon != status.daemonInstance) ||
                (m_handoff && (!status.findPeer(m_handoff->peerId) ||
                 !status.findPeer(m_handoff->peerId)->switchable() ||
                 status.findPeer(m_handoff->peerId)->connection != m_handoff->connection ||
                 m_handoff->layout != m_peerPlacements.generation()))) {
                recoverMultiPeerHandoff(tr("Handoff peer/session/layout changed"));
            }
            // Keep return authority fixed for the whole snapshot: processing A's
            // return must not let B's later row inherit the now-cleared handoff.
            const auto returnHandoff = m_handoff;
            const auto returnPeerId = returnHandoff ? returnHandoff->peerId : status.handoffPeerId;
            const auto returnConnection = returnHandoff ? returnHandoff->connection : status.handoffConnection;
            const bool ambiguousReturns = returnPeerId.isEmpty() &&
                std::count_if(events.peers.begin(), events.peers.end(), [](const auto& event) {
                    return event.move.has_value();
                }) > 1;
            for (const auto& event : events.peers) {
                if (event.acknowledgement && m_waitingForSwitchAck && m_handoff &&
                    event.peerId == m_handoff->peerId && event.connection == m_handoff->connection &&
                    event.ackRequestId == m_handoff->request &&
                    m_handoff->daemonInstance == status.daemonInstance &&
                    m_handoff->layout == m_peerPlacements.generation()) {
                    m_waitingForSwitchAck = false;
                    m_handoffLimit.stop();
                    m_logView->append(tr("Host switch acknowledged by its destination"));
                }
                if (event.move) {
                    if (ambiguousReturns || (!returnPeerId.isEmpty() &&
                        (event.peerId != returnPeerId || event.connection != returnConnection))) continue;
                    const auto* source = status.findPeer(event.peerId);
                    if (!source || !source->connected || !source->paired || !source->ready) continue;
                    const auto side = m_peerPlacements.side(event.peerId);
                    if (!side) continue; // Never infer source placement from another peer.
                    positionCursorFromPeerFlow(int(event.move->direction), event.move->position, side);
                    m_waitingForSwitchAck = false;
                    m_handoffLimit.stop();
                    m_handoff.reset();
                }
            }
        } else if (wasMultiPeer) {
            m_handoff.reset();
            m_clipboardPeerId.clear();
            pauseAutomaticEdges(tr("Multi-peer support lost; resume manually"));
        }
        updateStatusDisplay();
        emit statusUpdated(status, m_statusModel.topology());
        m_daemonConnected = true;
        updateAutomaticEdges();
        m_statusLabel->setText(tr("Local service running"));
        m_statusLabel->setToolTip(tr("The local Flow service is reachable. Remote connection status is shown on each computer card."));
        m_statusLabel->setStyleSheet(
            "background: #163332; border: 1px solid #2ad7cd; border-radius: 16px; "
            "padding: 8px 14px; color: #9ff4ed; font-weight: 700;");
        statusBar()->showMessage(tr("Connected to daemon"));
        updateDaemonStatusDisplay();
        if (legacySingleton) {
            m_clipboardController->observeStatus({
                .flowConnected = status.connected,
                .peerIdentity = m_statusModel.peerSessionIdentity(),
                .pendingId = status.clipboard.pending ? status.clipboard.id : QString(),
            });
        } else if (status.multiPeer()) {
            // Only a daemon-confirmed physical handoff or the UI's currently
            // pinned request chooses this broker's peer. selectedPeerId does not.
            if (!m_handoff && !status.handoffPeerId.isEmpty()) {
                m_clipboardPeerId = status.handoffPeerId;
                m_clipboardConnection = status.handoffConnection;
                m_clipboardDaemon = status.daemonInstance;
            }
            const auto* target = status.findPeer(m_clipboardPeerId);
            if (target && target->switchable() && target->connection == m_clipboardConnection &&
                status.daemonInstance == m_clipboardDaemon && status.flowEnabled) {
                m_clipboardController->setTarget({
                    .flowConnected = true,
                    .peerIdentity = status.daemonInstance + '\n' + target->id + '\n' + target->connection,
                    .pendingId = (!m_handoff || m_handoff->switchSent) && target->clipboard.pending
                        ? target->clipboard.id : QString(),
                    .peerId = target->id, .connection = target->connection,
                });
            } else {
                m_clipboardController->clearTarget();
            }
        } else {
            m_clipboardController->clearTarget(); // No unscoped transfer on an ambiguous/unsupported daemon.
        }
        return;
    }

    if (isStatus) {
        handleDaemonStatusLoss(true);
        return;
    }

    if ((command.trimmed().startsWith("service-enable") || command.trimmed().startsWith("service-disable")) &&
        response.startsWith("error")) {
        m_flowEnableInFlight = false;
        pauseAutomaticEdges(tr("Flow control failed; turn Flow off/on to retry"));
        m_pendingEnabledState.reset();
        if (m_flowToggleBtn != nullptr) {
            m_flowToggleBtn->setEnabled(true);
            m_flowToggleBtn->blockSignals(true);
            m_flowToggleBtn->setChecked(m_statusModel.status().flowEnabled);
            m_flowToggleBtn->blockSignals(false);
        }
    }

    if (command.trimmed() == "service-enable" && m_flowEnableInFlight && response.startsWith("ok")) {
        m_flowEnableInFlight = false;
        m_handoff.reset();
        m_handoffLimit.stop();
        m_autoBlocked = m_autoAway = m_autoReturning = m_ownershipWait = m_waitingForSwitchAck = false;
        m_returnGuard = true;
        m_autoResumeTimer.start(); // A closing helper must finish before requesting another session.
    }

    if (command.trimmed().startsWith("switch") && response.startsWith("error") && matchesHandoffCommand(command)) {
        if (m_handoff) recoverMultiPeerHandoff(tr("Host switch rejected"));
        else {
            m_waitingForSwitchAck = false;
            pauseAutomaticEdges(tr("Host switch rejected; resume automatic edges manually"));
        }
    }
    if (command.trimmed().startsWith("unpair ") && response.startsWith("ok peer removed")) {
        m_logView->append(tr("Computer removal completed; remote application is not confirmed."));
        return;
    }

    // Clipboard replies may contain reversible dataHex or quoted commands.
    if (command.trimmed().startsWith("clipboard"))
        m_logView->append(tr("Clipboard control request completed"));
    else
        m_logView->append(QString("[%1] Daemon: %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss")).arg(response));
}

void MainWindow::handleDaemonStatusLoss(bool invalidResponse) {
    pauseAutomaticEdges(invalidResponse ? tr("Invalid local service status") : tr("Local service connection lost"));
    m_daemonConnected = false;
    m_statusPollInFlight = false;
    m_flowEnableInFlight = false;
    m_waitingForSwitchAck = false;
    m_handoff.reset();
    m_handoffLimit.stop();
    m_clipboardPeerId.clear();
    m_pendingEnabledState.reset();
    m_statusModel.connectionLost();
    m_clipboardController->connectionLost();
    updateStatusDisplay();
    emit statusUpdated(m_statusModel.status(), m_statusModel.topology());
    m_statusLabel->setText(invalidResponse ? tr("Local service error") : tr("Local service unavailable"));
    m_statusLabel->setToolTip(tr("Peer status is unknown until a valid local service status is received."));
    m_statusLabel->setStyleSheet(
        "background: #352121; border: 1px solid #4d2d2d; border-radius: 16px; "
        "padding: 8px 14px; color: #ffb7b7; font-weight: 700;");
    statusBar()->showMessage(tr("Local service status unavailable · peer status unknown"));
    updateDaemonStatusDisplay();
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
    if (m_statusModel.status().multiPeer()) { addComputer(); return; }
    // Ordinary advertise chooses fresh pairing only when no peer is saved.
    // The explicit "pair" flag deletes saved trust and is not a Connect action.
    const QString command = QStringLiteral("advertise ms 30000\n");
    sendControlCommand(command);
    m_logView->append(
        QString("[%1] Sent: %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss"), command.trimmed()));
}

void MainWindow::onScan() {
    sendControlCommand("scan\n");
    m_logView->append(QString("[%1] Sent: scan").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onUnpair() {
    if (m_statusModel.status().multiPeer()) {
        m_logView->append(tr("Choose the specific computer's context menu to remove it from Flow"));
        return;
    }
    if (m_statusModel.status().protocolVersion >= 2 || m_statusModel.status().peers.size() > 1) return;
    pauseAutomaticEdges(tr("Unpairing; screen edges paused"));
    sendControlCommand("unpair\n");
    m_logView->append(QString("[%1] Sent: unpair").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onEnable() {
    m_flowEnableInFlight = true;
    m_pendingEnabledState = true;
    if (m_flowToggleBtn != nullptr)
        m_flowToggleBtn->setEnabled(false);
    sendControlCommand("service-enable\n");
    m_logView->append(QString("[%1] Sent: service-enable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onDisable() {
    m_flowEnableInFlight = false;
    m_pendingEnabledState = false;
    m_handoff.reset();
    m_waitingForSwitchAck = false;
    m_handoffLimit.stop();
    if (m_statusModel.status().multiPeer()) {
        m_clipboardPeerId.clear();
        m_clipboardController->clearTarget();
    }
    pauseAutomaticEdges(tr("Flow paused; portal edges disarmed"));
    updateClipboardStartup();
    if (m_flowToggleBtn != nullptr)
        m_flowToggleBtn->setEnabled(false);
    sendControlCommand("service-disable\n");
    m_logView->append(QString("[%1] Sent: service-disable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onPeerEnable() {
    if (m_statusModel.status().multiPeer()) {
        m_logView->append(tr("Choose the specific computer's context menu to enable it"));
        return;
    }
    if (m_statusModel.status().protocolVersion >= 2 || m_statusModel.status().peers.size() > 1) return;
    sendControlCommand("peer-enable\n");
    m_logView->append(QString("[%1] Sent: peer-enable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onPeerDisable() {
    if (m_statusModel.status().multiPeer()) {
        m_logView->append(tr("Choose the specific computer's context menu to disable it"));
        return;
    }
    if (m_statusModel.status().protocolVersion >= 2 || m_statusModel.status().peers.size() > 1) return;
    pauseAutomaticEdges(tr("Peer paused; portal edges disarmed"));
    sendControlCommand("peer-disable\n");
    m_logView->append(QString("[%1] Sent: peer-disable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::peerCommand(const QString& command, const QString& peerId) {
    const auto& status = m_statusModel.status();
    const auto request = targetedPeerCommand(status, command, peerId);
    if (!request) {
        m_logView->append(tr("This computer operation is unavailable; pairing was not forgotten"));
        return;
    }
    if (m_handoff && m_handoff->peerId == peerId && command != "peer-enable") {
        m_waitingForSwitchAck = false;
        m_handoff.reset();
        m_handoffLimit.stop();
        m_clipboardPeerId.clear();
        m_clipboardController->clearTarget();
        pauseAutomaticEdges(tr("Handoff destination changed; resume manually"));
    }
    sendControlCommand(*request);
}

void MainWindow::addComputer() {
    if (m_edgeTestOnly || !m_statusModel.status().daemonAvailable ||
        m_statusModel.status().peers.size() >= 2 || m_statusModel.status().advertising) return;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Add computer"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* hint = new QLabel(tr("Discover a computer running Flow, or enter its IPv4 address. Existing pairings are kept."));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto* choices = new QComboBox(&dialog);
    choices->setEditable(true);
    choices->setMinimumWidth(380);
    choices->setAccessibleName(tr("Discovered computer or manual IPv4 address"));
    layout->addWidget(choices);
    auto* discover = new QPushButton(tr("Discover computers"), &dialog);
    layout->addWidget(discover);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Add computer"));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    const auto daemon = m_statusModel.status().daemonInstance;
    const QPointer<QDialog> guard(&dialog);
    connect(discover, &QPushButton::clicked, &dialog, [this, guard, choices, discover, hint, daemon] {
        discover->setEnabled(false);
        hint->setText(tr("Discovering… No pairing is changed until you choose Add computer."));
        m_controlClient->send("scan timeout-ms 1500\n", static_cast<quint16>(m_daemonManager->controlPort()), 4000,
            [this, guard, choices, discover, hint, daemon](DaemonControlReply reply) {
            if (!guard) return;
            discover->setEnabled(true);
            if (!reply.transportSucceeded || !reply.text.startsWith("ok ") ||
                m_statusModel.status().daemonInstance != daemon) {
                hint->setText(tr("Discovery unavailable. You may enter a unicast IPv4 address."));
                return;
            }
            const auto manual = choices->currentText();
            choices->clear();
            static const QRegularExpression row("^([0-9.]+):[0-9]+\\s+host=([^\\r\\n]*)");
            QSet<QString> seen;
            for (const auto& line : reply.text.split('\n')) {
                const auto match = row.match(line.left(1024));
                const QHostAddress address(match.captured(1));
                if (!match.hasMatch() || address.protocol() != QAbstractSocket::IPv4Protocol ||
                    seen.contains(address.toString())) continue;
                seen.insert(address.toString());
                const auto host = match.captured(2).section(" flowChannel=", 0, 0);
                choices->addItem(tr("%1 @ %2").arg(host, address.toString()), address.toString());
                if (seen.size() >= 64) break;
            }
            if (!manual.trimmed().isEmpty()) choices->setEditText(manual);
            hint->setText(tr("Choose a discovered computer or enter its IPv4 address."));
        });
    });
    if (dialog.exec() != QDialog::Accepted) return;
    const auto index = choices->currentIndex();
    const auto text = index >= 0 && choices->currentText() == choices->itemText(index)
        ? choices->itemData(index).toString() : choices->currentText().trimmed();
    QHostAddress address;
    if (!address.setAddress(text) || address.protocol() != QAbstractSocket::IPv4Protocol ||
        address.isNull() || address.isMulticast() || address.isLoopback() ||
        address.toIPv4Address() == 0xffffffffu || address.toIPv4Address() == 0) {
        QMessageBox::warning(this, tr("Invalid address"), tr("Enter a unicast IPv4 address."));
        return;
    }
    if (m_statusModel.status().daemonInstance == daemon && m_statusModel.status().peers.size() < 2)
        sendControlCommand(QString("advertise add peer=%1 ms=30000\n").arg(address.toString()));
}

const PeerStatus* MainWindow::edgePeer(int side) const {
    const auto id = m_peerPlacements.peerAt(side);
    return id.isEmpty() ? nullptr : m_statusModel.status().findPeer(id);
}

bool MainWindow::matchesHandoffCommand(const QString& command) const {
    const auto fields = parseStatusLine(command);
    if (!fields.contains("peer-id"))
        return !m_statusModel.status().multiPeer();
    return m_handoff && fields.value("peer-id") == m_handoff->peerId &&
        fields.value("connection") == m_handoff->connection &&
        fields.value("request-id") == QString::number(m_handoff->request);
}

void MainWindow::beginPeerHandoff(const PeerStatus& peer, int direction, double position) {
    if (m_handoff || m_waitingForSwitchAck) return;
    const auto& status = m_statusModel.status();
    m_handoff = Handoff{peer.id, peer.connection, status.daemonInstance,
                       ++m_nextHandoffRequest, m_peerPlacements.generation(), false};
    m_waitingForSwitchAck = true;
    m_handoffLimit.start();
    m_clipboardPeerId = peer.id;
    m_clipboardConnection = peer.connection;
    m_clipboardDaemon = status.daemonInstance;
    const auto pinned = *m_handoff;
    m_clipboardController->publishForHandoff({
        .flowConnected = true,
        .peerIdentity = status.daemonInstance + '\n' + peer.id + '\n' + peer.connection,
        .pendingId = {}, .peerId = peer.id, .connection = peer.connection,
    }, [this, pinned, direction, position] {
        if (!m_handoff || m_handoff->request != pinned.request) return;
        const auto& current = m_statusModel.status();
        const auto* target = current.findPeer(pinned.peerId);
        if (!m_daemonConnected || !current.daemonAvailable || !current.flowEnabled ||
            current.handoffPending || current.removalPending ||
            !target || !target->switchable() || target->connection != pinned.connection ||
            current.daemonInstance != pinned.daemonInstance || m_autoBlocked ||
            pinned.layout != m_peerPlacements.generation() || m_pendingEnabledState ||
            (m_usePortal && current.localMouse != true)) {
            recoverMultiPeerHandoff(tr("Handoff became stale before switching"));
            return;
        }
        m_handoff->switchSent = true;
        if (m_usePortal) m_autoAway = true;
        sendControlCommand(QString("switch peer-id=%1 connection=%2 request-id=%3 direction=%4 pos=%5\n")
            .arg(pinned.peerId, pinned.connection).arg(pinned.request).arg(direction).arg(position, 0, 'f', 6));
    });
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

    if (m_edgeTestOnly) {
        m_logView->append(tr("No-switch edge: %1 pos=%2 (host switching is off)").arg(sideName).arg(pos, 0, 'f', 6));
        if (m_continuousEdgeTest->isChecked()) {
            if (++m_testEdges == 1) {
                m_testReturnGuard = true;
                m_logView->append(tr("Continuous test: first edge passed; move inward and cross again for the return guard"));
                m_testResumeTimer.start();
            } else {
                if (m_testGuardSeen) {
                    m_portalDetector->cancel(tr("Continuous no-switch test passed: edge, guard, edge; session closed"));
                    qInfo() << "Continuous no-switch portal test passed";
                } else m_portalDetector->cancel(tr("Missing return guard; continuous test failed"));
            }
        }
        return;
    }
    if (m_useClipboardPortal && m_portalClipboard->approvalPending()) {
        // A manually retried clipboard dialog may overlap an already prepared
        // edge session. The helper has released this activation; do not switch.
        m_returnGuard = true;
        m_logView->append(tr("Edge ignored during desktop approval; return guard required before switching"));
        return;
    }
    if (m_autoBlocked || m_ownershipWait || m_flowEnableInFlight || (m_usePortal && (m_autoAway || m_autoReturning ||
                                         (m_statusModel.status().multiPeer() && m_returnGuard) ||
                                         m_statusModel.status().localMouse != true))) {
        m_logView->append(tr("Automatic edge ignored while paused, away or local ownership is unverified"));
        return;
    }

    if (m_pendingEnabledState.has_value() || m_waitingForSwitchAck) {
        m_logView->append(tr("Edge ignored while pausing or awaiting the previous host switch"));
        return;
    }

    if (m_statusModel.status().multiPeer()) {
        const auto* peer = edgePeer(side);
        if (!m_daemonConnected || !m_statusModel.status().daemonAvailable ||
            m_statusModel.status().handoffPending || m_statusModel.status().removalPending ||
            !m_statusModel.status().flowEnabled || !peer || !peer->switchable() ||
            !std::isfinite(pos) || pos < 0 || pos > 1) {
            m_logView->append(tr("Assigned edge unavailable; no other computer will be substituted"));
            if (m_usePortal) { m_returnGuard = true; m_autoResumeTimer.start(); }
            return;
        }
        beginPeerHandoff(*peer, direction, pos);
        return;
    }
    if (m_statusModel.status().protocolVersion >= 2 || m_statusModel.status().peers.size() > 1) {
        m_logView->append(tr("Switching multiple computers requires a protocol-v2 multi-peer service"));
        return;
    }

    if (!m_statusModel.status().connected || !m_statusModel.status().ready || !m_statusModel.status().paired) {
        m_logView->append(QString("[%1] Edge trigger (ignored, Flow not connected): %2 pos=%3")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(sideName)
                              .arg(pos, 0, 'f', 6));
        return;
    }

    if (!m_statusModel.status().flowEnabled || !m_statusModel.status().peerEnabled) {
        m_logView->append(QString("[%1] Edge trigger ignored: Flow service is paused")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        return;
    }

    const auto expectedSide = resolvedPeerPlacementSide();
    if (!expectedSide.has_value()) {
        m_logView->append(QString("[%1] Edge trigger ignored: peer side unknown (local=%2 peer=%3)")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(channelText(m_statusModel.status().localChannel, "—"),
                                   channelText(m_statusModel.primaryPeer().channel)));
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

    if (m_usePortal) m_autoAway = true;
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

void MainWindow::pauseAutomaticEdges(const QString& reason) {
    if (!m_edgeTestOnly && (m_portalDetector->isActive() || m_statusModel.hasStatus() || m_autoAway))
        m_autoBlocked = true;
    m_autoResumeTimer.stop();
    m_autoAway = m_autoReturning = m_ownershipWait = false;
    m_portalDetector->cancel(reason);
    m_edgeLabel->setText(reason);
    updateEdgeControlVisibility();
}

void MainWindow::recoverMultiPeerHandoff(const QString& reason) {
    m_handoff.reset();
    m_waitingForSwitchAck = false;
    m_handoffLimit.stop();
    m_clipboardPeerId.clear();
    m_clipboardController->clearTarget();
    m_autoAway = false;
    m_returnGuard = true;
    if (m_usePortal && !m_edgeTestOnly && !m_autoBlocked) {
        if (!m_portalDetector->isActive()) {
            // Do not turn a transport recovery into a new consent request.
            pauseAutomaticEdges(reason);
            return;
        }
        m_autoReturning = m_ownershipWait = true;
        m_portalDetector->suspend();
        m_autoResumeTimer.start();
        m_edgeLabel->setText(reason + tr(" — waiting for local mouse and a guarded edge"));
    }
    onEdgeDetectorStatus(reason);
}

void MainWindow::updateAutomaticEdges() {
    updateClipboardStartup();
    updateEdgeControlVisibility();
    if (m_useClipboardPortal && m_portalClipboard->approvalPending())
        return; // Clipboard consent precedes the pointer consent dialog.
    if (m_edgeTestOnly || !m_usePortal || !PortalEdgeDetector::compiledIn() ||
        m_autoBlocked || m_flowEnableInFlight || m_pendingEnabledState == true ||
        !m_statusModel.hasStatus()) return;
    const auto& status = m_statusModel.status();
    if (!m_daemonConnected || !status.flowEnabled || m_pendingEnabledState == false) {
        if (m_portalDetector->isActive()) pauseAutomaticEdges(tr("Flow paused; portal edges disarmed"));
        else m_edgeLabel->setText(tr("Flow off — screen edges paused"));
        return;
    }
    if (status.multiPeer() && (status.handoffPending || status.removalPending)) {
        m_returnGuard = true;
        if (m_portalDetector->isActive()) m_portalDetector->suspend();
        m_edgeLabel->setText(tr("Flow handoff/removal in progress — capture paused, desktop approval retained"));
        return;
    }
    const auto side = resolvedPeerPlacementSide();
    const bool multiPeer = status.multiPeer();
    if (!multiPeer && (status.protocolVersion >= 2 || status.peers.size() > 1)) {
        if (m_portalDetector->isActive()) m_portalDetector->suspend();
        m_edgeLabel->setText(tr("Multi-peer targeting is unsupported by this service; switching is off"));
        return;
    }
    if (multiPeer)
        m_portalDetector->configureSides(m_peerPlacements.sides(), m_peerPlacements.generation());
    // Request consent on Flow-on/startup, not on the first mouse movement. The
    // helper prepares permission/EIS but cannot enable capture until RESUME. An
    // unknown placement uses the UI's default right edge only for preparation;
    // it cannot authorize switching, and a later placement change disarms safely.
    if (!m_portalDetector->isActive())
        m_portalDetector->start(side.value_or(EdgeDetector::Right), true, m_returnGuard, true, true);
    if ((!multiPeer && !side) || (multiPeer && m_peerPlacements.sides().isEmpty())) {
        m_edgeLabel->setText(tr("Desktop approval pending/ready; screen edges waiting for peer layout"));
        return;
    }
    const bool ready = multiPeer
        ? std::any_of(status.peers.begin(), status.peers.end(), [this](const auto& peer) {
            return peer.switchable() && m_peerPlacements.side(peer.id).has_value();
          })
        : status.connected && status.ready && status.paired && status.peerEnabled;
    if (!ready) {
        if (multiPeer && m_portalDetector->hasArmed()) m_portalDetector->suspend();
        m_edgeLabel->setText(tr("Desktop approval pending/ready; screen edges waiting for Flow readiness"));
        return;
    }
    if (m_autoAway || m_waitingForSwitchAck) return;
    if (status.localMouse != true) {
        if (m_portalDetector->isActive() && m_portalDetector->hasArmed()) {
            if (!m_ownershipWait)
                qInfo() << "Mouse ownership unconfirmed: suspending capture without discarding desktop approval";
            m_ownershipWait = true;
            m_returnGuard = true;
            m_portalDetector->suspend();
            m_edgeLabel->setText(tr("Mouse ownership unconfirmed — capture paused, desktop approval retained"));
        } else {
            m_edgeLabel->setText(tr("Automatic edges waiting for the configured mouse on Linux"));
        }
        return;
    }
    if (m_autoResumeTimer.isActive()) return;
    if (m_ownershipWait && !m_returnGuard) {
        m_ownershipWait = false;
        qInfo() << "Mouse ownership recovery completed: local confirmation and return guard passed";
    }
    if (m_autoReturning && !m_returnGuard) {
        qInfo() << "Automatic return completed: guard released and local mouse confirmed";
        m_autoReturning = false;
    }
    if (m_portalDetector->isActive()) m_portalDetector->resume(m_returnGuard);
}

void MainWindow::updateClipboardStartup() {
    if (m_edgeTestOnly || !m_useClipboardPortal) return;
    const bool flowOn = m_daemonConnected && m_statusModel.hasStatus() &&
        m_statusModel.status().flowEnabled && m_pendingEnabledState != false;
    m_clipboardPortalButton->setEnabled(!m_portalDetector->approvalPending() &&
                                       (flowOn || m_portalClipboard->requested()));
    // If Flow is turned off during automatic startup consent, cancel it rather
    // than leaving an unexpected dialog open or asking again on the next poll.
    if (!flowOn && m_portalClipboard->approvalPending()) {
        m_portalClipboard->stop();
        return;
    }
    if (m_clipboardStartup.takeRequest(flowOn && m_clipboardStartupCheck->isChecked() &&
                                      !m_portalClipboard->requested(), m_portalDetector->approvalPending())) {
        m_logView->append(tr("Startup desktop setup: clipboard approval first, then pointer approval"));
        m_portalClipboard->start();
    }
}

void MainWindow::configureEdgeBackend() {
    if (m_statusModel.hasStatus()) pauseAutomaticEdges(tr("Edge backend changed; resume manually"));
    m_portalDetector->cancel(tr("Edge backend changed; disarmed"));
    m_edgeDetector->stop();
    m_usePortal = m_edgeBackendCombo->currentData().toString() == QStringLiteral("portal");
    updateEdgeControlVisibility();
    if (m_usePortal) {
        if (!m_edgeTestOnly)
            m_edgeDetector->refreshDeviceCandidates(); // Device picker only; no motion worker.
        m_edgeLabel->setText(PortalEdgeDetector::compiledIn()
            ? (m_edgeTestOnly ? tr("Portal test — Arm requests pointer permission; no switching")
                             : tr("Flow on requests desktop pointer approval automatically"))
            : tr("Portal unavailable in this build — automatic edges remain off"));
    } else {
        const bool active = m_edgeDetector->start();
        m_edgeLabel->setText(active ? tr("Evdev: native X11 position confirmation active")
                                   : tr("Evdev cannot confirm global position; select portal edges"));
    }
    populateInputDeviceCombo();
}

void MainWindow::updateEdgeControlVisibility() {
    m_portalArmButton->setVisible(m_edgeTestOnly && m_usePortal);
    m_portalArmButton->setEnabled(PortalEdgeDetector::compiledIn());
    m_continuousEdgeTest->setVisible(m_edgeTestOnly);
    m_continuousEdgeTest->setEnabled(m_edgeTestOnly && m_usePortal && PortalEdgeDetector::compiledIn());
    const auto& status = m_statusModel.status();
    m_retryEdgesButton->setVisible(!m_edgeTestOnly && m_usePortal && PortalEdgeDetector::compiledIn() &&
        m_autoBlocked && !m_portalDetector->isActive() && m_daemonConnected && status.daemonAvailable &&
        status.flowEnabled && !m_pendingEnabledState && !m_flowEnableInFlight);
}

void MainWindow::retryAutomaticEdges() {
    if (m_retryEdgesButton->isHidden() || m_portalDetector->isActive() ||
        (m_useClipboardPortal && m_portalClipboard->approvalPending()))
        return;
    m_handoff.reset();
    m_handoffLimit.stop();
    m_waitingForSwitchAck = m_autoAway = m_autoReturning = m_ownershipWait = false;
    m_autoBlocked = false;
    m_returnGuard = true;
    m_autoResumeTimer.stop();
    updateAutomaticEdges();
}

void MainWindow::positionCursorFromPeerFlow(int direction, double pos, std::optional<int> sourceSide) {
    if (!std::isfinite(pos))
        return;
    if (m_usePortal && !m_edgeTestOnly) {
        // Repeated peer return notifications can precede the HID probe or guard
        // completion. Preserve that active return after m_autoAway was cleared;
        // otherwise a transient unknown probe incorrectly becomes a permanent
        // manual-resume pause. This never bypasses local confirmation or a guard.
        m_autoReturning = (m_autoReturning || m_autoAway || !m_portalDetector->hasArmed()) &&
            m_portalDetector->isActive() && !m_autoBlocked;
        if (m_autoReturning)
            qInfo() << "Automatic return: waiting for local mouse confirmation with capture disabled";
        m_autoAway = false;
        m_waitingForSwitchAck = false;
        m_returnGuard = true;
        m_autoResumeTimer.start();
        m_logView->append(m_autoBlocked || !m_portalDetector->isActive()
            ? tr("Peer returned: automatic edges are paused")
            : tr("Peer returned: automatic edges resume after a guarded boundary activation"));
        return;
    }
    m_portalDetector->cancel(tr("Peer returned: portal edges paused; rearm manually"));
    if (!EdgeDetector::supportsSystemCursorPosition() || m_usePortal) {
        m_logView->append(tr("Peer returned: no cursor warp attempted; rearm portal edges manually. "
                            "The compositor has not confirmed a new cursor position."));
        return;
    }
    const int placementSide = (sourceSide ? sourceSide : resolvedPeerPlacementSide()).value_or(
        direction == EdgeDetector::Reverse ? EdgeDetector::Left : EdgeDetector::Right);
    QVector<QRect> screens;
    for (auto* screen : QGuiApplication::screens())
        screens.append(screen->geometry());
    const auto placement = peerCursorPlacement(screens, placementSide, pos);
    if (!placement)
        return;
    const int x = placement->cursor.x();
    const int y = placement->cursor.y();
    const auto& total = placement->total;
    const auto& targetScreen = placement->screen;
    pos = placement->position;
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

std::optional<int> MainWindow::resolvedPeerPlacementSide() const {
    if (m_statusModel.status().multiPeer())
        return m_peerPlacements.side(m_statusModel.primaryPeer().id);
    return resolvePeerPlacement(m_userPeerPlacementSide, m_peerPlacementDirection, m_statusModel.inferredPeerSide());
}

void MainWindow::syncPeerPlacements() {
    const auto& status = m_statusModel.status();
    const auto generation = m_peerPlacements.generation();
    QStringList ids;
    for (const auto& peer : status.peers) ids.append(peer.id);
    m_peerPlacements.retain(ids);
    for (auto it = m_loadedPeerPlacements.begin(); it != m_loadedPeerPlacements.end();)
        if (!ids.contains(*it)) it = m_loadedPeerPlacements.erase(it); else ++it;
    QSettings settings;
    for (const auto& peer : status.peers) {
        if (m_loadedPeerPlacements.contains(peer.id)) continue;
        m_loadedPeerPlacements.insert(peer.id);
        const auto key = "flow/peerPlacements/" + QString::fromLatin1(peer.id.toUtf8().toHex());
        auto side = parsePeerPlacement(settings.value(key, "auto").toString());
        // Never apply the old global preference to two different identities.
        if (!settings.contains(key) && status.peers.size() == 1) {
            side = resolvePeerPlacement(m_userPeerPlacementSide, std::nullopt, m_statusModel.inferredPeerSide());
            if (!m_edgeTestOnly && side) settings.setValue(key, serializePeerPlacement(side));
        }
        if (!m_peerPlacements.assign(peer.id, side))
            m_logView->append(tr("Saved switching edges conflict; assign a free edge to %1").arg(peer.hostName));
    }
    if (generation != m_peerPlacements.generation()) {
        m_returnGuard = true;
        m_autoResumeTimer.start();
    }
}

bool MainWindow::applyPeerPlacementFor(const QString& peerId, std::optional<int> side, bool persist) {
    if (!m_statusModel.status().multiPeer() || !m_statusModel.status().findPeer(peerId)) return false;
    m_peerPlacementNotice.clear();
    if (m_handoff && m_peerPlacements.side(peerId) != side) {
        m_peerPlacementNotice = tr("Wait for the mouse to return before changing switching edges.");
        m_placementLabel->setText(m_peerPlacementNotice);
        return false;
    }
    const auto generation = m_peerPlacements.generation();
    if (!m_peerPlacements.assign(peerId, side)) {
        m_peerPlacementNotice = tr("That switching edge is already assigned. Choose another edge; no assignment was changed.");
        m_placementLabel->setText(m_peerPlacementNotice);
        m_logView->append(m_peerPlacementNotice);
        return false;
    }
    if (persist && !m_edgeTestOnly)
        QSettings().setValue("flow/peerPlacements/" + QString::fromLatin1(peerId.toUtf8().toHex()),
                             serializePeerPlacement(side));
    if (generation != m_peerPlacements.generation()) {
        m_returnGuard = true;
        m_autoResumeTimer.start();
        // No new helper or consent. A bounded Disable + barrier replacement is
        // completed in the existing pointer-only session before guarded resume.
        if (m_portalDetector->isActive())
            m_portalDetector->configureSides(m_peerPlacements.sides(), m_peerPlacements.generation());
    }
    updateMultiPeerCards();
    return true;
}

void MainWindow::updateMultiPeerPlacementHint() {
    if (m_dragGhostLabel && !m_dragGhostLabel->isHidden()) return;
    m_placementLabel->setText(m_peerPlacementNotice.isEmpty()
        ? tr("Drag each computer to its own switching edge, or use its context menu. "
             "Unassigned/offline edges never switch to a different computer.")
        : m_peerPlacementNotice);
}

void MainWindow::updateMultiPeerCards() {
    const auto& status = m_statusModel.status();
    if (!status.multiPeer()) return;
    if (!m_multiPeerLayoutActive) {
        m_multiPeerLayoutActive = true;
        m_peerCardsContainer->hide();
        m_multiPeerLayout->addWidget(m_localCardFrame, 2, 2, Qt::AlignCenter);
        m_multiPeerLayout->addWidget(m_connectionWidget, 7, 0, 1, 5, Qt::AlignCenter);
    }
    const QVector<QFrame*> frames{m_peerCardFrame, m_secondaryPeerCardFrame};
    const QVector<QLabel*> titles{m_peerCardTitleLabel, m_secondaryPeerCardTitleLabel};
    const QVector<QLabel*> details{m_peerCardDetailLabel, m_secondaryPeerCardDetailLabel};
    const QVector<QLabel*> states{m_peerCardStateLabel, m_secondaryPeerCardStateLabel};
    int ready = 0;
    quint64 totalFrames = 0;
    for (auto it = m_peerCardSlots.begin(); it != m_peerCardSlots.end();)
        if (!status.findPeer(it.key())) it = m_peerCardSlots.erase(it); else ++it;
    for (auto* frame : frames) {
        if (!status.findPeer(frame->property("peerId").toString())) {
            frame->hide();
            frame->setProperty("peerId", QVariant());
        }
    }
    for (const auto& peer : status.peers) {
        if (!m_peerCardSlots.contains(peer.id))
            m_peerCardSlots.insert(peer.id, m_peerCardSlots.values().contains(0) ? 1 : 0);
        const auto i = m_peerCardSlots.value(peer.id);
        totalFrames += peer.sessionFrames;
        if (peer.switchable()) ++ready;
        frames[i]->setProperty("peerId", peer.id);
        frames[i]->setAccessibleName(tr("%1 — peer placement and controls").arg(peer.hostName));
        titles[i]->setText(peer.hostName.isEmpty() ? peer.address.isEmpty() ? peer.id : peer.address : peer.hostName);
        const auto side = m_peerPlacements.side(peer.id);
        details[i]->setText(tr("%1\nChannel %2 · Edge: %3")
            .arg(peer.address, easySwitchChannelText(peer.channel),
                 side ? serializePeerPlacement(side) : tr("unassigned")));
        QString state;
        if (!status.daemonAvailable) state = tr("STATUS UNKNOWN");
        else if (!peer.enabled) state = tr("DISABLED");
        else if (!peer.connected) state = peer.paired ? tr("OFFLINE · PAIRED") : tr("OFFLINE · NOT PAIRED");
        else if (!peer.paired) state = tr("PAIRING");
        else state = peer.ready ? tr("CONNECTED") : tr("CONNECTING");
        states[i]->setText(state);
        states[i]->setToolTip(tr("Only this computer's live session facts are shown. "
                                "Use the context menu (keyboard Menu/Shift+F10) to choose its edge or controls."));
        states[i]->setStyleSheet(status.daemonAvailable && peer.connected && peer.ready
            ? "color: #9ff4ed; border-color: #5da69f;" : "color: #b1bec6; border-color: #687780;");
        int row = 6, col = i * 4;
        if (side) {
            row = *side == EdgeDetector::Top ? 0 : *side == EdgeDetector::Bottom ? 4 : 2;
            col = *side == EdgeDetector::Left ? 0 : *side == EdgeDetector::Right ? 4 : 2;
        }
        auto* frame = frames[i];
        const auto index = m_multiPeerLayout->indexOf(frame);
        int oldRow = -1, oldCol = -1, rowSpan = 0, colSpan = 0;
        if (index >= 0)
            m_multiPeerLayout->getItemPosition(index, &oldRow, &oldCol, &rowSpan, &colSpan);
        // Routine status polling must not hide, reparent, or move a card
        // out from under Qt's implicit mouse grab during a drag.
        if (oldRow != row || oldCol != col)
            m_multiPeerLayout->addWidget(frame, row, col, Qt::AlignCenter);
        if (frame->isHidden()) frame->show();
    }
    m_connectedLabel->setText(status.daemonAvailable
        ? tr("%1 of %2 computers ready").arg(ready).arg(status.peers.size())
        : tr("Peer status unknown · local service unavailable"));
    m_localCardStateLabel->setText(!status.daemonAvailable ? tr("THIS COMPUTER") :
        !status.flowEnabled ? tr("FLOW PAUSED") : ready ? tr("CONNECTED") : tr("THIS COMPUTER"));
    m_enabledLabel->setText(!status.daemonAvailable ? tr("Flow state unknown · waiting for the local service") :
        status.flowEnabled ? tr("Flow is on · screen edges follow desktop approval and mouse readiness")
                           : tr("Flow is off · automatic screen-edge switching is paused"));
    if (!m_useClipboardPortal) {
        const auto* target = status.findPeer(m_clipboardPeerId);
        m_clipboardLabel->setText(!status.daemonAvailable ? tr("Clipboard unavailable") :
            target && target->clipboard.pending ? tr("Clipboard update pending from handoff computer") :
            tr("Clipboard follows assigned-edge handoffs"));
    }
    m_sessionFramesLabel->setText(status.daemonAvailable ? tr("%1 session frames").arg(totalFrames) : tr("Session frames —"));
    m_connectionLineLeft->hide();
    m_connectionLineRight->hide();
    m_connectionWidget->show();
    m_advertiseBtn->setVisible(status.peers.size() < 2);
    m_advertiseBtn->setEnabled(!m_edgeTestOnly && status.daemonAvailable && !status.advertising);
    m_advertiseBtn->setText(status.advertising ? tr("Searching…") : tr("Add computer"));
    m_advertiseBtn->setToolTip(tr("Add another Flow computer without replacing existing pairing"));
    m_unpairBtn->hide(); // Removal is explicitly per card, never a global forget.
    updateMultiPeerPlacementHint();
}

void MainWindow::applyPeerPlacement(std::optional<int> side, bool persist) {
    if (m_statusModel.status().multiPeer()) {
        if (persist) applyPeerPlacementFor(m_statusModel.primaryPeer().id, side, true);
        return;
    }
    const int resolvedSide = side.value_or(EdgeDetector::Right);
    if (m_portalDetector && m_appliedPeerPlacementSide != resolvedSide)
        pauseAutomaticEdges(tr("Peer edge changed; resume manually"));
    if (persist) {
        m_userPeerPlacementSide = side;
        if (!m_edgeTestOnly) {
            QSettings settings;
            settings.setValue(kPeerPlacementSettingKey, serializePeerPlacement(side));
        }
    }
    if (m_topologyClusterLayout == nullptr || m_connectionBridgeLayout == nullptr || m_peerCardFrame == nullptr ||
        m_connectionWidget == nullptr || m_connectionLineLeft == nullptr || m_connectionLineRight == nullptr ||
        m_localCardFrame == nullptr) {
        return;
    }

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
    if (!m_usePortal && m_edgeDetector->start()) {
        m_logView->append(QString("[%1] Mouse → %2")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(index == 0 ? QStringLiteral("Auto (probe)") : path));
        m_edgeLabel->setText(tr("Edge detect: active"));
    } else if (!m_usePortal) {
        m_logView->append(
            QString("[%1] Edge detection unavailable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        m_edgeLabel->setText(tr("Edge detect: unavailable"));
    }
    populateInputDeviceCombo();

    // Auto affects edge detection only; it leaves the CLI-owned mouse unchanged.
    if (path.isEmpty() || m_edgeTestOnly)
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
    if (m_edgeTestOnly) return;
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
    if (m_edgeTestOnly) return;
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
    handleDaemonStatusLoss(false);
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
        m_daemonToggleBtn->setToolTip(tr("Stop the local service started by this UI"));
        m_daemonToggleBtn->setEnabled(true);
    } else if (m_daemonConnected) {
        m_daemonStatusLabel->setText(tr("Running · managed externally"));
        m_daemonStatusLabel->setStyleSheet("color: #9ff4ed; font-weight: 700;");
        m_daemonToggleBtn->setText(tr("External"));
        m_daemonToggleBtn->setToolTip(tr("This service was started outside the UI; its lifecycle is controlled externally"));
        m_daemonToggleBtn->setEnabled(false);
    } else {
        m_daemonStatusLabel->setText(tr("Unavailable"));
        m_daemonStatusLabel->setStyleSheet("color: #ffb7b7; font-weight: 700;");
        m_daemonToggleBtn->setText(tr("Start"));
        m_daemonToggleBtn->setToolTip(tr("Start the local Flow service"));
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
    const QPoint freePos = centralWidget()->mapFromGlobal(globalPos) - m_dragGrabOffset;
    const auto fallbackSide = placementSideFromPoint(globalPos,
        m_localCardFrame->mapToGlobal(m_localCardFrame->rect().center()));
    const auto placement = peerDragPlacement(localRect, peerSize, freePos, fallbackSide);
    m_dropHighlightSide = placement.highlightedSide;
    m_peerCardFrame->move(placement.topLeft);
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
    if (!m_statusModel.status().multiPeer() && m_multiPeerLayoutActive) {
        m_multiPeerLayoutActive = false;
        m_peerCardsLayout->addWidget(m_peerCardFrame);
        m_peerCardsLayout->addWidget(m_secondaryPeerCardFrame);
        m_topologyClusterLayout->addWidget(m_peerCardsContainer, 1);
        m_topologyClusterLayout->addWidget(m_connectionWidget);
        m_topologyClusterLayout->addWidget(m_localCardFrame, 1);
    }
    if (!m_statusModel.hasStatus()) {
        m_connectedLabel->setText(tr("Waiting for local service status"));
        m_flowChannelLabel->setText(tr("Local Channel —"));
        m_flowChannelLabel->setToolTip(QString());
        m_advertisingLabel->setText(tr("Advertising idle"));
        m_enabledLabel->setText(tr("Flow enable state unknown"));
        m_sessionFramesLabel->setText(tr("Frames --"));
        if (!m_autoBlocked) m_edgeLabel->setText(tr("Edge detection idle"));
        m_clipboardLabel->setText(tr("Clipboard idle"));
        m_peerCardTitleLabel->setText(tr("No paired peer"));
        m_peerCardDetailLabel->setText(tr("Start advertising to discover another computer."));
        m_peerCardDetailLabel->setVisible(true);
        m_peerCardStateLabel->setText(tr("STATUS UNKNOWN"));
        m_peerCardFrame->hide();
        m_peerCardsContainer->hide();
        m_connectionWidget->hide();
        m_placementLabel->setText(tr("No peer found yet. Start Flow on another computer, then choose Connect."));
        m_flowToggleBtn->setEnabled(false);
        if (m_secondaryPeerCardFrame != nullptr)
            m_secondaryPeerCardFrame->hide();
        m_localCardTitleLabel->setText(localHostDisplayName());
        m_localCardDetailLabel->setText(tr("This computer"));
        m_localCardDetailLabel->setVisible(true);
        m_localCardStateLabel->setText(tr("THIS COMPUTER"));
        m_connectionLineLeft->setVisible(false);
        m_connectionLineRight->setVisible(false);
        m_advertiseBtn->setVisible(false);
        m_advertiseBtn->setEnabled(false);
        m_unpairBtn->setVisible(false);
        m_unpairBtn->setEnabled(false);
        return;
    }

    const auto& status = m_statusModel.status();
    const auto& topology = m_statusModel.topology();
    const auto& peer = m_statusModel.primaryPeer();
    const bool hasPrimaryPeer = peer.hasIdentity();
    const bool hasSecondaryPeer = topology.secondary && topology.secondary->hasIdentity();
    if (!status.multiPeer()) {
        m_peerCardFrame->setVisible(hasPrimaryPeer);
        m_peerCardsContainer->setVisible(hasPrimaryPeer || hasSecondaryPeer);
    }
    m_connectionWidget->show();
    if (!status.daemonAvailable) {
        m_connectedLabel->setText(tr("Peer status unknown · local service unavailable"));
    } else if (status.connected && status.ready && status.paired) {
        m_connectedLabel->setText(tr("Peer connection established"));
    } else if (status.connected && !status.paired) {
        m_connectedLabel->setText(tr("Pairing · waiting for peer confirmation"));
    } else if (status.connected) {
        m_connectedLabel->setText(tr("Setting up the connection"));
    } else if (status.advertising && status.pairing) {
        m_connectedLabel->setText(tr("Looking for a peer to pair with…"));
    } else if (status.paired) {
        m_connectedLabel->setText(tr("Peer offline · pairing saved"));
    } else {
        m_connectedLabel->setText(tr("Connect another computer"));
    }

    QString peerCardTitle = peer.hostName;
    if (peerCardTitle.isEmpty() || peerCardTitle == "—")
        peerCardTitle = !peer.address.isEmpty() ? peer.address : tr("No paired peer");

    m_flowChannelLabel->setText(tr("Local Channel %1").arg(easySwitchChannelText(status.localChannel, "—")));
    m_flowChannelLabel->setToolTip(tr("Flow protocol channel: %1").arg(channelText(status.localChannel, "—")));
    m_advertisingLabel->setText(status.advertising ? tr("Discoverable · %1s remaining").arg(status.advertiseRemaining.count() / 1000)
                                              : tr("Discovery idle"));

    if (m_pendingEnabledState.has_value() && status.flowEnabled == m_pendingEnabledState.value() &&
        (!m_pendingEnabledState.value() || !m_flowEnableInFlight))
        m_pendingEnabledState.reset();
    const bool displayedEnabled = m_pendingEnabledState.value_or(status.flowEnabled);
    m_enabledLabel->setText(status.flowEnabled ? tr("Flow is on · screen edges follow desktop approval and mouse readiness")
                                             : tr("Flow is off · automatic screen-edge switching is paused"));
    if (status.daemonAvailable && status.flowEnabled && status.connected && !status.paired) {
        m_enabledLabel->setText(tr("Flow is on · pairing may take over a minute while the peer confirms settings"));
        m_advertisingLabel->setText(tr("Pairing in progress"));
    }
    m_flowToggleBtn->blockSignals(true);
    m_flowToggleBtn->setChecked(displayedEnabled);
    m_flowToggleBtn->blockSignals(false);
    m_flowToggleBtn->setEnabled(!m_edgeTestOnly && !m_pendingEnabledState.has_value());
    if (!status.daemonAvailable) {
        m_enabledLabel->setText(tr("Flow state unknown · waiting for the local service"));
        m_flowToggleBtn->setEnabled(false);
        m_advertisingLabel->setText(tr("Discovery status unknown"));
    }

    m_sessionFramesLabel->setText(status.daemonAvailable ? tr("%1 session frames").arg(status.sessionFrames)
                                                       : tr("Session frames —"));

    if (m_useClipboardPortal)
        m_clipboardLabel->setText(m_portalClipboard->status());
    else if (!status.daemonAvailable)
        m_clipboardLabel->setText(tr("Clipboard unavailable"));
    else if (status.clipboard.pending && status.clipboard.format == "file")
        m_clipboardLabel->setText(tr("Receiving files…"));
    else if (status.clipboard.pending)
        m_clipboardLabel->setText(tr("Clipboard update pending"));
    else
        m_clipboardLabel->setText(status.connected && status.ready ? tr("Clipboard ready") : tr("Clipboard idle"));
    m_localCardTitleLabel->setText(localHostDisplayName());
    m_localCardDetailLabel->setText(tr("Channel %1").arg(easySwitchChannelText(status.localChannel, "—")));
    m_localCardDetailLabel->setVisible(true);
    if (status.multiPeer()) {
        updateMultiPeerCards();
        return;
    }
    QString localStateText;
    if (!status.daemonAvailable)
        localStateText = tr("THIS COMPUTER");
    else if (!status.flowEnabled)
        localStateText = tr("FLOW PAUSED");
    else if (status.connected && status.ready)
        localStateText = tr("CONNECTED");
    else if (status.paired)
        localStateText = tr("THIS COMPUTER");
    else
        localStateText = tr("IDLE");
    m_localCardStateLabel->setText(localStateText);
    m_peerCardTitleLabel->setText(peerCardTitle);
    if (!peer.hasIdentity())
        m_peerCardDetailLabel->setText(tr("Enable Flow on another computer, then choose Connect."));
    else if (!peer.address.isEmpty() && peerCardTitle != peer.address)
        m_peerCardDetailLabel->setText(tr("%1\nChannel %2").arg(peer.address, easySwitchChannelText(peer.channel)));
    else
        m_peerCardDetailLabel->setText(tr("Channel %1").arg(easySwitchChannelText(peer.channel)));
    m_peerCardDetailLabel->setVisible(true);
    const bool primaryConnected = topology.primary && topology.primary->connected;
    QString peerStateText;
    if (!status.daemonAvailable)
        peerStateText = tr("STATUS UNKNOWN");
    else if (!peer.enabled)
        peerStateText = tr("DISABLED");
    else if (primaryConnected && !status.paired)
        peerStateText = tr("PAIRING");
    else if (primaryConnected)
        peerStateText = status.ready ? tr("CONNECTED") : tr("CONNECTING");
    else if (status.paired)
        peerStateText = tr("OFFLINE · PAIRED");
    else
        peerStateText = peer.hasIdentity() ? tr("OFFLINE") : tr("NOT PAIRED");
    m_peerCardStateLabel->setText(peerStateText);
    m_peerCardStateLabel->setStyleSheet(status.daemonAvailable && primaryConnected
        ? "color: #9ff4ed; border-color: #5da69f;" : "color: #b1bec6; border-color: #687780;");
    const QString offlineExplanation = tr("Offline means no active Flow connection. Saved pairing does not indicate availability or power state.");
    if (!status.daemonAvailable)
        m_peerCardStateLabel->setToolTip(tr("The local service is unavailable; this computer's connection status cannot be checked."));
    else if (primaryConnected && !status.paired)
        m_peerCardStateLabel->setToolTip(tr("The tunnel is open, but peer Settings are not confirmed. Pairing may take over a minute."));
    else if (primaryConnected)
        m_peerCardStateLabel->setToolTip(tr("The Flow tunnel is open; the connection summary shows whether setup is complete."));
    else
        m_peerCardStateLabel->setToolTip(offlineExplanation);
    const auto& secondaryPeer = topology.secondary;
    if (m_secondaryPeerCardFrame != nullptr) {
        if (secondaryPeer.has_value()) {
            const QString secondaryTitle =
                !secondaryPeer->hostName.isEmpty() ? secondaryPeer->hostName : secondaryPeer->address;
            m_secondaryPeerCardTitleLabel->setText(secondaryTitle);
            if (!secondaryPeer->address.isEmpty() && secondaryTitle != secondaryPeer->address) {
                m_secondaryPeerCardDetailLabel->setText(
                    tr("%1\nChannel %2")
                        .arg(secondaryPeer->address, easySwitchChannelText(secondaryPeer->channel)));
            } else {
                m_secondaryPeerCardDetailLabel->setText(
                    tr("Channel %1").arg(easySwitchChannelText(secondaryPeer->channel)));
            }
            m_secondaryPeerCardDetailLabel->setVisible(true);
            QString secondaryStateText;
            if (!status.daemonAvailable)
                secondaryStateText = tr("STATUS UNKNOWN");
            else if (!secondaryPeer->enabled)
                secondaryStateText = tr("DISABLED");
            else if (secondaryPeer->connected)
                secondaryStateText = tr("CONNECTED");
            else
                secondaryStateText = tr("OFFLINE · PAIRED");
            m_secondaryPeerCardStateLabel->setText(secondaryStateText);
            m_secondaryPeerCardStateLabel->setStyleSheet(status.daemonAvailable && secondaryPeer->connected
                ? "color: #9ff4ed; border-color: #5da69f;" : "color: #b1bec6; border-color: #687780;");
            m_secondaryPeerCardStateLabel->setToolTip(!status.daemonAvailable ? m_peerCardStateLabel->toolTip()
                : secondaryPeer->connected ? tr("This peer has an active Flow connection.") : offlineExplanation);
            m_secondaryPeerCardFrame->show();
        } else {
            m_secondaryPeerCardFrame->hide();
        }
    }
    m_connectionLineLeft->setVisible(topology.showBridge);
    m_connectionLineRight->setVisible(topology.showBridge);
    m_advertiseBtn->setVisible(!status.paired);
    m_advertiseBtn->setEnabled(status.daemonAvailable && !status.advertising);
    m_advertiseBtn->setText(status.advertising ? tr("Searching…") : tr("Connect"));
    m_advertiseBtn->setToolTip(status.advertising ? tr("Searching for a Flow peer and starting pairing")
                                               : tr("Discover and pair, or reconnect without clearing saved pairing"));
    m_unpairBtn->setVisible(status.paired);
    m_unpairBtn->setEnabled(status.daemonAvailable && status.paired);
    applyPeerPlacement(resolvedPeerPlacementSide(), false);

    if (!hasPrimaryPeer) {
        m_placementLabel->setText(status.advertising && status.pairing
                                      ? tr("Searching for another computer…")
                                      : tr("No peer found. Choose Connect to search."));
    } else if (const auto direction = resolvedPeerPlacementSide(); direction.has_value()) {
        QString directionName;
        if (direction.value() == EdgeDetector::Left)
            directionName = tr("left");
        else if (direction.value() == EdgeDetector::Right)
            directionName = tr("right");
        else if (direction.value() == EdgeDetector::Top)
            directionName = tr("top");
        else
            directionName = tr("bottom");
        m_placementLabel->setText(tr("Peer on the %1 · drag its card to change the switching edge").arg(directionName));
    } else {
        m_placementLabel->setText(tr("Drag the peer card to choose a switching edge."));
    }
    if (status.protocolVersion >= 2 || status.peers.size() > 1) {
        m_placementLabel->setText(tr("This service does not advertise multi-peer targeting. "
                                    "Automatic switching and clipboard routing are unavailable."));
        m_unpairBtn->setEnabled(false);
    }
}

}  // namespace logi::flow::ui
