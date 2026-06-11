#include "logi/flow/ui/MainWindow.hpp"

#include "logi/flow/ui/EdgeDetector.hpp"
#include "logi/flow/ui/StatusLine.hpp"

#include <QByteArray>
#include <QClipboard>
#include <QCursor>
#include <QDateTime>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QStatusBar>
#include <QTcpSocket>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>
#include <QVector>

namespace logi::flow::ui {

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    setupUi();

    // Poll fast enough that peer-return cursor placement happens before the
    // handoff visibly lingers at the desktop's default position.
    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(100);
    connect(m_pollTimer, &QTimer::timeout, this, &MainWindow::onPollStatus);

    // Edge detector — uses /dev/input for Wayland/X11 compatibility
    m_edgeDetector = new EdgeDetector(this);
    connect(m_edgeDetector, &EdgeDetector::edgeTriggered, this, &MainWindow::onEdgeTriggered);
    connect(m_edgeDetector, &EdgeDetector::errorOccurred, this, &MainWindow::onEdgeDetectorError);
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, &MainWindow::onClipboardChanged);

    // Start edge detection immediately (independent of daemon connection)
    if (m_edgeDetector->start()) {
        m_logView->append(
            QString("[%1] Edge detection started").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        m_edgeLabel->setText(tr("Edge detect: active"));
    } else {
        m_logView->append(
            QString("[%1] Edge detection unavailable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
        m_edgeLabel->setText(tr("Edge detect: unavailable"));
    }

    // Start polling daemon after event loop starts
    QTimer::singleShot(500, this, [this]() {
        m_pollTimer->start();
        onPollStatus();  // immediate first poll
    });
}

MainWindow::~MainWindow() {
    if (m_edgeDetector)
        m_edgeDetector->stop();
    m_pollTimer->stop();
}

void MainWindow::setupUi() {
    setWindowTitle(tr("Logi Flow for Linux"));
    setMinimumSize(600, 500);

    auto* central = new QWidget(this);
    setCentralWidget(central);
    auto* mainLayout = new QVBoxLayout(central);

    // --- Status group ---
    auto* statusGroup = new QGroupBox(tr("Flow Daemon Status"));
    auto* statusLayout = new QVBoxLayout(statusGroup);

    auto* infoRow = new QHBoxLayout;
    m_statusLabel = new QLabel(tr("Connecting to daemon..."));
    m_statusLabel->setStyleSheet("font-weight: bold;");
    infoRow->addWidget(m_statusLabel);
    infoRow->addStretch();
    statusLayout->addLayout(infoRow);

    // Grid of key metrics
    auto* gridLayout = new QHBoxLayout;
    auto* col1 = new QVBoxLayout;
    m_connectedLabel = new QLabel(tr("Flow: --"));
    col1->addWidget(m_connectedLabel);
    m_peerLabel = new QLabel(tr("Peer: --"));
    col1->addWidget(m_peerLabel);
    m_flowChannelLabel = new QLabel(tr("Channel: --"));
    col1->addWidget(m_flowChannelLabel);
    gridLayout->addLayout(col1);

    auto* col2 = new QVBoxLayout;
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
    auto* actionsGroup = new QGroupBox(tr("Actions"));
    auto* actionsLayout = new QHBoxLayout(actionsGroup);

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
    auto* logGroup = new QGroupBox(tr("Log"));
    auto* logLayout = new QVBoxLayout(logGroup);
    m_logView = new QTextEdit;
    m_logView->setReadOnly(true);
    logLayout->addWidget(m_logView);
    mainLayout->addWidget(logGroup, 1);  // stretch

    statusBar()->showMessage(tr("Polling daemon on 127.0.0.1:59900..."));
}

// --- One-shot TCP command: connect, send, read response, close ---
void MainWindow::sendControlCommand(const QString& command) {
    QTcpSocket* sock = new QTcpSocket(this);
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
    connect(sock, QOverload<QAbstractSocket::SocketError>::of(&QAbstractSocket::error), this,
            [this, sock](QAbstractSocket::SocketError) {
#else
    connect(sock, &QAbstractSocket::errorOccurred, this, [this, sock](QAbstractSocket::SocketError) {
#endif
                if (sock->property("command").toString().trimmed().startsWith("clipboard pull"))
                    m_clipboardPullInFlight = false;
                m_daemonConnected = false;
                if (sock->property("command").toString().trimmed().startsWith("status")) {
                    m_statusPollInFlight = false;
                    m_statusLabel->setText(tr("Daemon not running ✗"));
                    m_statusLabel->setStyleSheet("font-weight: bold; color: red;");
                    statusBar()->showMessage(tr("Daemon disconnected"));
                }
            });

    QTimer::singleShot(3000, sock, [this, sock]() {
        if (sock->state() == QAbstractSocket::UnconnectedState)
            return;
        const QString cmd = sock->property("command").toString();
        if (cmd.trimmed().startsWith("status"))
            m_statusPollInFlight = false;
        if (cmd.trimmed().startsWith("clipboard pull"))
            m_clipboardPullInFlight = false;
        if (!cmd.trimmed().startsWith("status")) {
            m_logView->append(QString("[%1] Daemon command timed out: %2")
                                  .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                                  .arg(cmd.trimmed()));
        }
        sock->abort();
    });

    sock->connectToHost("127.0.0.1", 59900);
}

void MainWindow::handleControlResponse(const QString& command, const QString& response) {
    const bool isStatus = command.trimmed().startsWith("status");
    if (isStatus)
        m_statusPollInFlight = false;
    if (command.trimmed().startsWith("clipboard pull")) {
        m_clipboardPullInFlight = false;
        if (response.startsWith("ok ")) {
            const auto map = parseStatusLine(response);
            if (map.value("pending", "0") == "1") {
                bool seqOk = false;
                const quint64 sequenceId = map.value("seq", "0").toULongLong(&seqOk);
                const QString formatName = map.value("format");
                const QByteArray data = QByteArray::fromHex(map.value("hex").toUtf8());
                if (seqOk && formatName.startsWith("text/plain")) {
                    m_applyingRemoteClipboard = true;
                    QGuiApplication::clipboard()->setText(QString::fromUtf8(data));
                    m_applyingRemoteClipboard = false;
                    m_lastRemoteClipboardSeq = sequenceId;
                    m_lastSentClipboardHex = QString::fromUtf8(data.toHex());
                    m_logView->append(QString("[%1] Applied remote clipboard seq=%2 bytes=%3")
                                          .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                                          .arg(sequenceId)
                                          .arg(data.size()));
                    return;
                }
            }
        }
    }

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

    if (command.trimmed().startsWith("switch") && response.startsWith("error"))
        m_waitingForSwitchAck = false;

    m_logView->append(QString("[%1] Daemon: %2").arg(QDateTime::currentDateTime().toString("HH:mm:ss")).arg(response));
}

void MainWindow::onClipboardChanged() {
    if (m_applyingRemoteClipboard || !m_daemonConnected || !m_flowConnected)
        return;

    const QByteArray text = QGuiApplication::clipboard()->text().toUtf8();
    if (text.isEmpty())
        return;

    const QString hex = QString::fromUtf8(text.toHex());
    if (hex == m_lastSentClipboardHex)
        return;

    m_lastSentClipboardHex = hex;
    sendControlCommand(QString("clipboard format=text/plain hex=%1\n").arg(hex));
    m_logView->append(QString("[%1] Sent local clipboard bytes=%2")
                          .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                          .arg(text.size()));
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
    sendControlCommand("enable\n");
    m_logView->append(QString("[%1] Sent: enable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onDisable() {
    sendControlCommand("disable\n");
    m_logView->append(QString("[%1] Sent: disable").arg(QDateTime::currentDateTime().toString("HH:mm:ss")));
}

void MainWindow::onEdgeTriggered(int direction, double pos) {
    QString dirName = direction == 0 ? "reverse" : "forward";
    m_edgeLabel->setText(tr("Edge: %1 pos=%2").arg(dirName).arg(pos, 0, 'f', 3));

    if (!m_flowConnected) {
        m_logView->append(QString("[%1] Edge trigger (ignored, Flow not connected): %2 pos=%3")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(dirName)
                              .arg(pos, 0, 'f', 6));
        return;
    }

    const auto expectedDirection = expectedEdgeDirection();
    if (!expectedDirection.has_value()) {
        m_logView->append(QString("[%1] Edge trigger ignored: peer side unknown (local=%2 peer=%3)")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(m_flowChannel, m_peerChannel));
        return;
    }

    if (direction != expectedDirection.value()) {
        const QString expectedName = expectedDirection.value() == 0 ? "reverse" : "forward";
        m_logView->append(QString("[%1] Edge trigger ignored: %2 edge, peer is on %3 edge")
                              .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
                              .arg(dirName, expectedName));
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

void MainWindow::positionCursorFromPeerFlow(int direction, double pos) {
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
    const bool enterFromLeft = direction == EdgeDetector::Forward;
    const int desiredY = total.top() + int(pos * double(std::max(1, total.height() - 1)));

    auto hasScreenAt = [&screens](const QPoint& point) {
        for (const QRect& screen : screens) {
            if (screen.contains(point))
                return true;
        }
        return false;
    };

    auto verticalDistance = [desiredY](const QRect& screen) {
        if (desiredY < screen.top())
            return screen.top() - desiredY;
        if (desiredY > screen.bottom())
            return desiredY - screen.bottom();
        return 0;
    };

    QRect targetScreen;
    int bestDistance = 0;
    for (const QRect& screen : screens) {
        const int y = std::clamp(desiredY, screen.top(), screen.bottom());
        const QPoint outside = enterFromLeft ? QPoint(screen.left() - 1, y) : QPoint(screen.right() + 1, y);
        if (hasScreenAt(outside))
            continue;

        const int distance = verticalDistance(screen);
        if (!targetScreen.isValid() || distance < bestDistance) {
            targetScreen = screen;
            bestDistance = distance;
        }
    }

    if (!targetScreen.isValid()) {
        for (const QRect& screen : screens) {
            const int distance = verticalDistance(screen);
            if (!targetScreen.isValid() || distance < bestDistance) {
                targetScreen = screen;
                bestDistance = distance;
            }
        }
    }

    if (!targetScreen.isValid())
        return;

    const int margin = 2;
    const int x = enterFromLeft ? targetScreen.left() + margin : targetScreen.right() - margin;
    const int y = std::clamp(desiredY, targetScreen.top(), targetScreen.bottom());
    QCursor::setPos(x, y);
    if (m_edgeDetector)
        m_edgeDetector->setCursorPosition(double(x - total.left()), double(y - total.top()), true);
    m_logView->append(QString("[%1] Peer Flow positioned cursor: direction=%2 pos=%3 -> x=%4 y=%5 screen=%6,%7 %8x%9")
                          .arg(QDateTime::currentDateTime().toString("HH:mm:ss"))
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
    if (m_peerPlacementDirection.has_value())
        return m_peerPlacementDirection.value();

    bool localOk = false;
    bool peerOk = false;
    const int localChannel = m_flowChannel.toInt(&localOk);
    const int peerChannel = m_peerChannel.toInt(&peerOk);
    if (!localOk || !peerOk || localChannel < 0 || peerChannel < 0)
        return m_flowPaired ? std::optional<int>(EdgeDetector::Forward) : std::nullopt;

    if (localChannel == peerChannel) {
        // Easy-Switch slot identity is not physical left/right placement. When
        // both peers use the same slot, keep Flow usable and fall back to the
        // common single-peer layout: peer to the right.
        return m_flowPaired ? std::optional<int>(EdgeDetector::Forward) : std::nullopt;
    }

    return peerChannel < localChannel ? EdgeDetector::Reverse : EdgeDetector::Forward;
}

void MainWindow::updateStatusDisplay() {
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
    const bool firstStatus = !m_seenStatus;
    m_seenStatus = true;

    // Flow status
    m_flowConnected = map.value("connected", "0") == "1";
    m_flowPaired = map.value("paired", "0") == "1";
    if (m_flowConnected) {
        m_connectedLabel->setText(tr("Flow: ✓ Connected"));
        m_connectedLabel->setStyleSheet("color: green; font-weight: bold;");
    } else if (m_flowPaired) {
        m_connectedLabel->setText(tr("Flow: ✓ Paired (idle)"));
        m_connectedLabel->setStyleSheet("color: #8a6d1d; font-weight: bold;");
    } else {
        m_connectedLabel->setText(tr("Flow: ✗ Disconnected"));
        m_connectedLabel->setStyleSheet("color: gray;");
    }

    // Peer
    m_peerHostName = map.value("peer", "—");
    m_peerAddress = map.value("peerAddress");
    m_peerChannel = map.value("peerChannel", "unknown");
    QString peerDisplay = m_peerHostName;
    if ((peerDisplay.isEmpty() || peerDisplay == "—") && !m_peerAddress.isEmpty())
        peerDisplay = m_peerAddress;
    if (!m_peerAddress.isEmpty() && peerDisplay != m_peerAddress)
        peerDisplay += QString(" @ %1").arg(m_peerAddress);
    if (peerDisplay.isEmpty())
        peerDisplay = "—";
    m_peerLabel->setText(tr("Peer: %1 (ch %2)").arg(peerDisplay).arg(m_peerChannel));

    // Flow channel
    m_flowChannel = map.value("flowChannel", "—");
    m_flowChannelLabel->setText(tr("Channel: %1").arg(m_flowChannel));

    // Advertising
    m_advertising = map.value("advertising", "0") == "1";
    m_clipboardPending = map.value("clipboardPending", "0") == "1";
    m_advertiseRemainingMs = map.value("advertiseRemainingMs", "0").toInt();
    m_advertisingLabel->setText(m_advertising ? tr("Advertising: ✓ (%1s left)").arg(m_advertiseRemainingMs / 1000)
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
    if (seqOk && peerFlowSeq > 0) {
        bool dirOk = false;
        bool posOk = false;
        const int direction = map.value("peerFlowDirection", "-1").toInt(&dirOk);
        const double pos = map.value("peerFlowPos", "0.5").toDouble(&posOk);
        if (dirOk && posOk) {
            m_peerPlacementDirection =
                direction == EdgeDetector::Reverse ? EdgeDetector::Forward : EdgeDetector::Reverse;
            if (firstStatus) {
                m_lastPeerFlowSeq = peerFlowSeq;
            } else if (peerFlowSeq != m_lastPeerFlowSeq) {
                m_lastPeerFlowSeq = peerFlowSeq;
                positionCursorFromPeerFlow(direction, pos);
            }
        }
    }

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

    bool clipboardSeqOk = false;
    const quint64 clipboardSeq = map.value("clipboardSeq", "0").toULongLong(&clipboardSeqOk);
    if (m_clipboardPending && clipboardSeqOk && clipboardSeq > 0 && clipboardSeq != m_lastRemoteClipboardSeq &&
        !m_clipboardPullInFlight) {
        m_clipboardPullInFlight = true;
        sendControlCommand("clipboard pull\n");
    }
}

}  // namespace logi::flow::ui
