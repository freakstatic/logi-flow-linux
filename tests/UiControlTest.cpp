#include "logi/flow/ui/DaemonControlClient.hpp"
#include "logi/flow/ui/DaemonManager.hpp"
#include "logi/flow/ui/StatusLine.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>

#include <functional>
#include <iostream>
#include <stdexcept>

namespace {
namespace ui = logi::flow::ui;
namespace control = logi::flow::control;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

bool await(const std::function<bool()>& done, int timeoutMs = 3000) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!done() && elapsed.elapsed() < timeoutMs)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return done();
}

void statusContract() {
    const control::FlowStatus status{control::FlowMove{7, 0, 0.25}, control::SwitchAcknowledgement{8, 2}};
    const auto text = control::formatFlowStatus(status);
    require(
        text ==
            " peerFlow.seq=7 peerFlow.direction=0 peerFlow.position=0.250000 peerFlow.ackSeq=8 peerFlow.ackTarget=2",
        "control field formatting changed");
    const auto parsed = ui::parseFlowStatus(ui::parseStatusLine(QString::fromStdString("ok" + text + "\n")));
    require(parsed.move && parsed.move->sequence == 7 && parsed.move->direction == 0 && parsed.move->position == 0.25,
            "daemon movement fields do not reach the UI model");
    require(parsed.acknowledgement && parsed.acknowledgement->sequence == 8 && parsed.acknowledgement->target == 2,
            "daemon ACK fields do not reach the UI model");
    for (const auto* position : {"nan", "inf", "-0.1", "1.1", "garbage"}) {
        auto fields = ui::parseStatusLine(QString::fromStdString("ok" + text));
        fields[control::kMovePosition] = position;
        require(!ui::parseFlowStatus(fields).move, "invalid movement position accepted");
    }
    require(!ui::parseFlowStatus({}).move && !ui::parseFlowStatus({}).acknowledgement,
            "absent status fields invented a movement or ACK");
}

void controlClient() {
    // Ephemeral loopback port: never connect to the live daemon.
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost, 0), "fake control server failed");
    ui::DaemonControlClient client;
    int completions = 0;
    ui::DaemonControlReply reply;
    auto complete = [&](ui::DaemonControlReply result) {
        ++completions;
        reply = std::move(result);
    };
    QByteArray command;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto* socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket, &command] {
            command += socket->readAll();
            socket->write("ok frag");
            QTimer::singleShot(10, socket, [socket] {
                socket->write("mented\n");
                socket->disconnectFromHost();
            });
        });
        QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    });
    client.send("status\n", server.serverPort(), 100, complete);
    require(await([&] { return completions == 1; }), "fragmented reply did not complete");
    require(reply.transportSucceeded && reply.text == "ok fragmented" && command == "status\n",
            "fragmented response or configured port was lost");
    QElapsedTimer settled;
    settled.start();
    require(await([&] { return settled.elapsed() > 150; }), "timer failed");
    require(completions == 1, "disconnect/error/timeout completed twice");

    server.disconnect();
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto* socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket] {
            socket->readAll();  // Closing with unread request bytes can reset/truncate TCP.
            socket->write(QByteArray(ui::DaemonControlClient::kMaxResponseBytes + 1, 'x'));
            socket->disconnectFromHost();
        });
        QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    });
    client.send("overflow\n", server.serverPort(), 1000, complete);
    const bool overflowCompleted = await([&] { return completions == 2; });
    require(overflowCompleted && !reply.transportSucceeded, "oversized reply was not rejected");

    server.disconnect();
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto* socket = server.nextPendingConnection();
        QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    });
    client.send("timeout\n", server.serverPort(), 30, complete);
    require(await([&] { return completions == 3; }) && !reply.transportSucceeded, "timeout did not fail once");
    server.close();
    client.send("refused\n", server.serverPort(), 30, complete);
    require(await([&] { return completions == 4; }) && !reply.transportSucceeded, "connection failure did not finish");
}

int fakeDaemon() {
    const bool redirected = QFileInfo("/proc/self/fd/1").symLinkTarget() == QProcess::nullDevice() &&
                            QFileInfo("/proc/self/fd/2").symLinkTarget() == QProcess::nullDevice();
    QFile output;
    output.open(1, QIODevice::WriteOnly);
    output.write(QByteArray(3 * 1024 * 1024, 'x'));
    output.close();
    QFile errors;
    errors.open(2, QIODevice::WriteOnly);
    errors.write(QByteArray(3 * 1024 * 1024, 'y'));
    errors.close();
    QFile marker(qEnvironmentVariable("LOGI_FLOW_FAKE_CHILD_RESULT"));
    if (!marker.open(QIODevice::WriteOnly))
        return 2;
    marker.write(redirected ? "redirected" : "buffered");
    return redirected ? 0 : 1;
}

void managedOutput() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory failed");
    const auto path = directory.filePath("child-result");
    qputenv("LOGI_FLOW_FAKE_CHILD_RESULT", path.toUtf8());
    QTcpServer portReservation;
    require(portReservation.listen(QHostAddress::LocalHost, 0), "port reservation failed");
    const auto port = portReservation.serverPort();
    portReservation.close();
    ui::DaemonManager manager;
    manager.setControlPort(port);
    manager.setCliBinaryPath(QCoreApplication::applicationFilePath());
    bool stopped = false;
    QObject::connect(&manager, &ui::DaemonManager::daemonStopped, &manager, [&] { stopped = true; });
    manager.ensureDaemonRunning();
    require(await([&] { return stopped; }), "managed fake child did not finish");
    QFile marker(path);
    require(marker.open(QIODevice::ReadOnly) && marker.readAll() == "redirected",
            "managed daemon output is not redirected");
    require(!manager.ownsDaemon(), "completed child remains owned");
    qunsetenv("LOGI_FLOW_FAKE_CHILD_RESULT");
}
}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (app.arguments().value(1) == "daemon")
        return fakeDaemon();
    try {
        statusContract();
        controlClient();
        managedOutput();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
