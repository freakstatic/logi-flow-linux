#include "ui/MainWindow.h"
#include "ui/EdgeDetector.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QLabel>
#include <QPushButton>
#include <QTextEdit>
#include <QStatusBar>
#include <QTimer>
#include <QTcpSocket>
#include <QDateTime>
#include <QRegularExpression>
#include <QGuiApplication>
#include <QScreen>
#include <QCursor>
#include <QDebug>

namespace logi {

// --- Helper: parse key=value from space-separated status line ---
static QMap<QString, QString> parseStatusLine(const QString &line)
{
    QMap<QString, QString> map;
    QString cleaned = line.startsWith("ok ") ? line.mid(3) : line;
    const QStringList parts = cleaned.split(QRegularExpression("\\s+"));
    for (const QString &part : parts) {
        int eq = part.indexOf('=');
        if (eq > 0) {
            map.insert(part.left(eq), part.mid(eq + 1));
        }
    }
    return map;
}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setupUi();

    // Poll timer — poll daemon status every 3 seconds
    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(3000);
    connect(m_pollTimer, &QTimer::timeout, this, &MainWindow::onPollStatus);

    // Edge detector — uses /dev/input for Wayland/X11 compatibility
    m_edgeDetector = new EdgeDetector(this);
    connect(m_edgeDetector, &EdgeDetector::edgeTriggered, this, &MainWindow::onEdgeTriggered);
    connect(m_edgeDetector, &EdgeDetector::errorOccurred, this, &MainWindow::onEdgeDetectorError);

    // Start edge detection immediately (independent of daemon connection)
    if (m_edgeDetector->start()) {
        m_logView->append(QString("[%1] Edge detection started")
            .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        m_edgeLabel->setText(tr("Edge detect: active"));
    } else {
        m_logView->append(QString("[%1] Edge detection unavailable")
            .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        m_edgeLabel->setText(tr("Edge detect: unavailable"));
    }

    // Start polling daemon after event loop starts
    QTimer::singleShot(500, this, [this]() {
        m_pollTimer->start();
        onPollStatus(); // immediate first poll
    });
}

MainWindow::~MainWindow()
{
    if (m_edgeDetector) m_edgeDetector->stop();
    m_pollTimer->stop();
}

void MainWindow::setupUi()
{
    setWindowTitle(tr("Logi Flow for Linux"));
    setMinimumSize(600, 500);

    auto *central = new QWidget(this);
    setCentralWidget(central);
    auto *mainLayout = new QVBoxLayout(central);

    // --- Status group ---
    auto *statusGroup = new QGroupBox(tr("Flow Daemon Status"));
    auto *statusLayout = new QVBoxLayout(statusGroup);

    auto *infoRow = new QHBoxLayout;
    m_statusLabel = new QLabel(tr("Connecting to daemon..."));
    m_statusLabel->setStyleSheet("font-weight: bold;");
    infoRow->addWidget(m_statusLabel);
    infoRow->addStretch();
    statusLayout->addLayout(infoRow);

    // Grid of key metrics
    auto *gridLayout = new QHBoxLayout;
    auto *col1 = new QVBoxLayout;
    m_connectedLabel = new QLabel(tr("Flow: --"));
    col1->addWidget(m_connectedLabel);
    m_peerLabel = new QLabel(tr("Peer: --"));
    col1->addWidget(m_peerLabel);
    m_flowChannelLabel = new QLabel(tr("Channel: --"));
    col1->addWidget(m_flowChannelLabel);
    gridLayout->addLayout(col1);

    auto *col2 = new QVBoxLayout;
    m_advertisingLabel = new QLabel(tr("Advertising: --"));
    col2->addWidget(m_advertisingLabel);
    m_enabledLabel = new QLabel(tr("Enabled: --"));
    col2->addWidget(m_enabledLabel);
    m_sessionFramesLabel = new QLabel(tr("Frames: --"));
    col2->addWidget(m_sessionFramesLabel);
    m_edgeLabel = new QLabel(tr("Edge detect: idle"));
    col2->addWidget(m_edgeLabel);
    gridLayout->addLayout(col2);
    statusLayout->addLayout(gridLayout);

    mainLayout->addWidget(statusGroup);

    // --- Actions group ---
    auto *actionsGroup = new QGroupBox(tr("Actions"));
    auto *actionsLayout = new QHBoxLayout(actionsGroup);

    m_advertiseBtn = new QPushButton(tr("Advertise (30s)"));
    connect(m_advertiseBtn, &QPushButton::clicked, this, &MainWindow::onAdvertise);
    actionsLayout->addWidget(m_advertiseBtn);

    m_scanBtn = new QPushButton(tr("Scan"));
    connect(m_scanBtn, &QPushButton::clicked, this, &MainWindow::onScan);
    actionsLayout->addWidget(m_scanBtn);

    m_unpairBtn = new QPushButton(tr("Unpair"));
    connect(m_unpairBtn, &QPushButton::clicked, this, &MainWindow::onUnpair);
    actionsLayout->addWidget(m_unpairBtn);

    m_enableBtn = new QPushButton(tr("Enable Peer"));
    connect(m_enableBtn, &QPushButton::clicked, this, &MainWindow::onEnable);
    actionsLayout->addWidget(m_enableBtn);

    m_disableBtn = new QPushButton(tr("Disable Peer"));
    connect(m_disableBtn, &QPushButton::clicked, this, &MainWindow::onDisable);
    actionsLayout->addWidget(m_disableBtn);

    mainLayout->addWidget(actionsGroup);

    // --- Log view ---
    auto *logGroup = new QGroupBox(tr("Log"));
    auto *logLayout = new QVBoxLayout(logGroup);
    m_logView = new QTextEdit;
    m_logView->setReadOnly(true);
    logLayout->addWidget(m_logView);
    mainLayout->addWidget(logGroup, 1); // stretch

    statusBar()->showMessage(tr("Polling daemon on 127.0.0.1:59900..."));
}

// --- One-shot TCP command: connect, send, read response, close ---
void MainWindow::sendControlCommand(const QString &command)
{
    QTcpSocket *sock = new QTcpSocket(this);
    sock->setProperty("command", command);
    sock->setProperty("buffer", QByteArray());

    connect(sock, &QTcpSocket::connected, this, [sock]() {
        const QString cmd = sock->property("command").toString();
        sock->write(cmd.toUtf8());
        sock->flush();
    });

    connect(sock, &QTcpSocket::readyRead, this, [sock]() {
        QByteArray buffer = sock->property("buffer").toByteArray();
        buffer.append(sock->readAll());
        sock->setProperty("buffer", buffer);
    });

    connect(sock, &QTcpSocket::disconnected, this, [this, sock]() {
        const QString cmd = sock->property("command").toString();
        const QString response = QString::fromUtf8(sock->property("buffer").toByteArray()).trimmed();
        if (!response.isEmpty())
            handleControlResponse(cmd, response);
        sock->deleteLater();
    });

#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
    connect(sock, QOverload<QAbstractSocket::SocketError>::of(&QAbstractSocket::error),
            this, [this, sock](QAbstractSocket::SocketError) {
#else
    connect(sock, &QAbstractSocket::errorOccurred, this,
            [this, sock](QAbstractSocket::SocketError) {
#endif
        m_daemonConnected = false;
        if (sock->property("command").toString().trimmed().startsWith("status")) {
            m_statusLabel->setText(tr("Daemon not running ✗"));
            m_statusLabel->setStyleSheet("font-weight: bold; color: red;");
            statusBar()->showMessage(tr("Daemon disconnected"));
        }
    });

    QTimer::singleShot(3000, sock, [this, sock]() {
        if (sock->state() == QAbstractSocket::UnconnectedState)
            return;
        const QString cmd = sock->property("command").toString();
        if (!cmd.trimmed().startsWith("status")) {
            m_logView->append(QString("[%1] Daemon command timed out: %2")
                .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                .arg(cmd.trimmed()));
        }
        sock->abort();
    });

    sock->connectToHost("127.0.0.1", 59900);
}

void MainWindow::handleControlResponse(const QString &command, const QString &response)
{
    const bool isStatus = command.trimmed().startsWith("status");

    if (isStatus && (response.startsWith("ok ") || response == "ok")) {
        m_statusResponse = response;
        updateStatusDisplay();
        emit statusUpdated(m_flowConnected, m_peerHostName, m_statusResponse);
        m_daemonConnected = true;
        m_statusLabel->setText(tr("Daemon connected ✓"));
        m_statusLabel->setStyleSheet("font-weight: bold; color: green;");
        statusBar()->showMessage(tr("Connected to daemon"));
        return;
    }

    if (isStatus) {
        m_daemonConnected = false;
        m_statusLabel->setText(tr("Daemon status error ✗"));
        m_statusLabel->setStyleSheet("font-weight: bold; color: red;");
        statusBar()->showMessage(response);
        return;
    }

    m_logView->append(QString("[%1] Daemon: %2")
        .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
        .arg(response));
}

void MainWindow::onPollStatus()
{
    sendControlCommand("status\n");
}

void MainWindow::onAdvertise()
{
    sendControlCommand("advertise ms 30000\n");
    m_logView->append(QString("[%1] Sent: advertise 30s")
        .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onScan()
{
    sendControlCommand("scan\n");
    m_logView->append(QString("[%1] Sent: scan")
        .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onUnpair()
{
    sendControlCommand("unpair\n");
    m_logView->append(QString("[%1] Sent: unpair")
        .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onEnable()
{
    sendControlCommand("enable\n");
    m_logView->append(QString("[%1] Sent: enable")
        .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onDisable()
{
    sendControlCommand("disable\n");
    m_logView->append(QString("[%1] Sent: disable")
        .arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onEdgeTriggered(int direction, double pos)
{
    QString dirName = direction == 0 ? "reverse" : "forward";
    m_edgeLabel->setText(tr("Edge: %1 pos=%2").arg(dirName).arg(pos, 0, 'f', 3));

    if (!m_flowConnected) {
        m_logView->append(QString("[%1] Edge trigger (ignored, Flow not connected): %2 pos=%3")
            .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
            .arg(dirName).arg(pos, 0, 'f', 6));
        return;
    }

    const int expectedDirection = expectedEdgeDirection();
    if (expectedDirection < 0) {
        m_logView->append(QString("[%1] Edge trigger ignored: peer side unknown (local=%2 peer=%3)")
            .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
            .arg(m_flowChannel, m_peerChannel));
        return;
    }

    if (direction != expectedDirection) {
        const QString expectedName = expectedDirection == 0 ? "reverse" : "forward";
        m_logView->append(QString("[%1] Edge trigger ignored: %2 edge, peer is on %3 edge")
            .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
            .arg(dirName, expectedName));
        return;
    }

    // Let the daemon use the known peerChannel/Easy-Switch mapping instead of
    // hardcoding a HID channel here. Flow channel = Easy-Switch host index + 1.
    QString cmd = QString("switch direction=%1 pos=%2 count=4\n")
        .arg(direction)
        .arg(pos, 0, 'f', 6);

    sendControlCommand(cmd);

    m_logView->append(QString("[%1] Edge trigger: %2 pos=%3")
        .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
        .arg(dirName).arg(pos, 0, 'f', 6));
}

void MainWindow::onEdgeDetectorError(const QString &message)
{
    m_logView->append(QString("[%1] Edge detector error: %2")
        .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
        .arg(message));
    m_edgeLabel->setText(tr("Edge detect: error"));
}

void MainWindow::positionCursorFromPeerFlow(int direction, double pos)
{
    QRect total;
    for (auto *screen : QGuiApplication::screens())
        total = total.united(screen->geometry());
    if (total.isEmpty())
        return;

    // Do not warp the real OS cursor on inbound handoff: preserve the user's
    // last local cursor position. We only sync EdgeDetector's internal relative
    // tracker to the current cursor so future edge checks start from reality,
    // not from the old center/default.
    const QPoint cursor = QCursor::pos();
    if (m_edgeDetector)
        m_edgeDetector->setCursorPosition(double(cursor.x() - total.left()), double(cursor.y() - total.top()), false);
    m_logView->append(QString("[%1] Peer Flow kept cursor: direction=%2 pos=%3 current x=%4 y=%5")
        .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
        .arg(direction).arg(std::clamp(pos, 0.0, 1.0), 0, 'f', 6).arg(cursor.x()).arg(cursor.y()));
}

int MainWindow::expectedEdgeDirection() const
{
    bool localOk = false;
    bool peerOk = false;
    const int localChannel = m_flowChannel.toInt(&localOk);
    const int peerChannel = m_peerChannel.toInt(&peerOk);
    if (!localOk || !peerOk || localChannel <= 0 || peerChannel <= 0 || localChannel == peerChannel)
        return -1;

    // Channels are Easy-Switch slots + 1. In the horizontal Flow layout,
    // lower slot numbers are left of higher slot numbers.
    return peerChannel < localChannel ? EdgeDetector::Reverse : EdgeDetector::Forward;
}

void MainWindow::updateStatusDisplay()
{
    if (m_statusResponse.isEmpty()) {
        m_connectedLabel->setText(tr("Flow: --"));
        m_peerLabel->setText(tr("Peer: --"));
        m_flowChannelLabel->setText(tr("Channel: --"));
        m_advertisingLabel->setText(tr("Advertising: --"));
        m_enabledLabel->setText(tr("Enabled: --"));
        m_sessionFramesLabel->setText(tr("Frames: --"));
        return;
    }

    auto map = parseStatusLine(m_statusResponse);

    // Flow connected
    m_flowConnected = map.value("connected", "0") == "1";
    m_connectedLabel->setText(tr("Flow: %1").arg(m_flowConnected ? "✓ Connected" : "✗ Disconnected"));
    m_connectedLabel->setStyleSheet(m_flowConnected ? "color: green; font-weight: bold;" : "color: gray;");

    // Peer
    m_peerHostName = map.value("peer", "—");
    m_peerChannel = map.value("peerChannel", "unknown");
    m_peerLabel->setText(tr("Peer: %1 (ch %2)").arg(m_peerHostName).arg(m_peerChannel));

    // Flow channel
    m_flowChannel = map.value("flowChannel", "—");
    m_flowChannelLabel->setText(tr("Channel: %1").arg(m_flowChannel));

    // Advertising
    m_advertising = map.value("advertising", "0") == "1";
    m_advertiseRemainingMs = map.value("advertiseRemainingMs", "0").toInt();
    m_advertisingLabel->setText(m_advertising
        ? tr("Advertising: ✓ (%1s left)").arg(m_advertiseRemainingMs / 1000)
        : tr("Advertising: ✗"));

    // Enabled
    m_enabled = map.value("enabled", "true") == "true";
    m_enabledLabel->setText(tr("Enabled: %1").arg(m_enabled ? "✓" : "✗ (disabled by peer)"));
    m_enabledLabel->setStyleSheet(m_enabled ? "color: green;" : "color: orange;");

    // Session frames
    m_sessionFrames = map.value("sessionFrames", "0").toInt();
    m_sessionFramesLabel->setText(tr("Frames: %1").arg(m_sessionFrames));

    m_sessionKeyId = map.value("sessionKeyId", "");

    bool seqOk = false;
    const quint64 peerFlowSeq = map.value("peerFlowSeq", "0").toULongLong(&seqOk);
    if (seqOk && peerFlowSeq > 0 && peerFlowSeq != m_lastPeerFlowSeq) {
        bool dirOk = false;
        bool posOk = false;
        const int direction = map.value("peerFlowDirection", "-1").toInt(&dirOk);
        const double pos = map.value("peerFlowPos", "0.5").toDouble(&posOk);
        if (dirOk && posOk) {
            m_lastPeerFlowSeq = peerFlowSeq;
            positionCursorFromPeerFlow(direction, pos);
        }
    }
}

} // namespace logi