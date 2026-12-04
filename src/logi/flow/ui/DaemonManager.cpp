#include "logi/flow/ui/DaemonManager.hpp"

#include "logi/flow/ui/CliProcessJob.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QStandardPaths>
#include <QStringList>
#include <QTcpSocket>
#include <QTimer>

#include <algorithm>
#include <memory>
#include <utility>

namespace logi::flow::ui {
namespace {
constexpr int kProbeConnectTimeoutMs = 300;
constexpr int kProbeReplyTimeoutMs = 100;
constexpr int kShortCliTimeoutMs = 15000;
}  // namespace

DaemonManager::DaemonManager(QObject* parent) : QObject(parent) {
    discoverCliBinaryPath();
}

DaemonManager::~DaemonManager() {
    if (_probe_socket) {
        _probe_socket->disconnect(this);
        _probe_socket->abort();
        _probe_socket = nullptr;
    }
    auto stopShortProcess = [](QProcess* process) {
        if (process && process->state() != QProcess::NotRunning) {
            process->kill();
            process->waitForFinished(1000);
        }
    };
    stopShortProcess(_hid_process);
    stopShortProcess(_settings_process);
    stopShortProcess(_device_command_process);
    if (_daemon_process && _daemon_process->state() != QProcess::NotRunning) {
        _daemon_process->terminate();
        if (!_daemon_process->waitForFinished(2000)) {
            _daemon_process->kill();
            _daemon_process->waitForFinished(1000);
        }
    }
}

void DaemonManager::setCliBinaryPath(const QString& path) {
    _cli_binary_path = path;
}

QString DaemonManager::cliBinaryPath() const {
    return _cli_binary_path;
}

void DaemonManager::setControlPort(int port) {
    if (port > 0 && port <= 65535)
        _control_port = port;
}

int DaemonManager::controlPort() const {
    return _control_port;
}

void DaemonManager::probeDaemon() {
    startProbe(false);
}

void DaemonManager::ensureDaemonRunning() {
    if (ownsDaemon())
        return;
    startProbe(true);
}

void DaemonManager::startProbe(bool startIfUnreachable) {
    _start_after_probe = _start_after_probe || startIfUnreachable;
    if (_probe_socket)
        return;

    auto* socket = new QTcpSocket(this);
    _probe_socket = socket;
    auto completed = std::make_shared<bool>(false);
    auto connected = std::make_shared<bool>(false);

    auto finish = [this, socket, completed](bool reachable) {
        if (std::exchange(*completed, true))
            return;
        if (_probe_socket == socket)
            _probe_socket = nullptr;
        socket->disconnect(this);
        socket->abort();
        socket->deleteLater();
        _last_probe_reachable = reachable;
        const bool shouldStart = std::exchange(_start_after_probe, false);
        emit daemonReachable(reachable);
        if (!shouldStart)
            return;
        if (reachable) {
            emit daemonStarted();
            return;
        }
        if (!ownsDaemon())
            launchDaemonProcess();
    };

    connect(socket, &QTcpSocket::connected, this, [socket, connected, finish] {
        *connected = true;
        // Probe liveness without requesting state. Status/pull are non-consuming;
        // clipboard acknowledgement is an explicit, separate command.
        socket->write("__healthcheck__\n");
        socket->flush();
        QTimer::singleShot(kProbeReplyTimeoutMs, socket, [finish] { finish(true); });
    });
    connect(socket, &QTcpSocket::readyRead, this, [finish] { finish(true); });
    connect(socket, &QTcpSocket::disconnected, this, [connected, finish] { finish(*connected); });
    connect(socket, &QAbstractSocket::errorOccurred, this,
            [connected, finish](QAbstractSocket::SocketError) { finish(*connected); });
    QTimer::singleShot(kProbeConnectTimeoutMs, socket, [connected, finish] { finish(*connected); });
    socket->connectToHost(QStringLiteral("127.0.0.1"), static_cast<quint16>(_control_port));
}

void DaemonManager::launchDaemonProcess() {
    if (_cli_binary_path.isEmpty())
        discoverCliBinaryPath();
    const QFileInfo binaryInfo(_cli_binary_path);
    if (!binaryInfo.exists() || !binaryInfo.isExecutable()) {
        emit errorOccurred(tr("Could not find an executable logi-flow-cli binary"));
        return;
    }

    auto* process = new QProcess(this);
    _daemon_process = process;
    // The UI reads state over TCP; it does not display the daemon's stdout/stderr.
    // Do not retain an unbounded lifetime of child output in QProcess buffers.
    process->setStandardOutputFile(QProcess::nullDevice());
    process->setStandardErrorFile(QProcess::nullDevice());
    connect(process, &QProcess::started, this, &DaemonManager::daemonStarted);
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            &DaemonManager::onProcessFinished);
    connect(process, &QProcess::errorOccurred, this, &DaemonManager::onProcessError);

    // Let the CLI resolve the saved mouse by stable identity.
    QStringList arguments{QStringLiteral("daemon"), QStringLiteral("--forever"), QStringLiteral("--control-port"),
                          QString::number(_control_port)};
    process->start(_cli_binary_path, arguments);
}

void DaemonManager::stopDaemon() {
    if (!ownsDaemon())
        return;
    _daemon_process->terminate();
    QProcess* process = _daemon_process;
    QTimer::singleShot(2000, process, [process]() {
        if (process->state() != QProcess::NotRunning)
            process->kill();
    });
}

bool DaemonManager::ownsDaemon() const {
    return _daemon_process != nullptr && _daemon_process->state() != QProcess::NotRunning;
}

void DaemonManager::enumerateHidDevices() {
    if (_hid_process && _hid_process->state() != QProcess::NotRunning)
        return;
    if (_cli_binary_path.isEmpty())
        discoverCliBinaryPath();
    const QFileInfo binaryInfo(_cli_binary_path);
    if (!binaryInfo.exists() || !binaryInfo.isExecutable()) {
        emit errorOccurred(tr("Could not find an executable logi-flow-cli binary"));
        return;
    }

    auto* process = new CliProcessJob(
        this,
        [this](CliProcessResult result) {
            _hid_process = nullptr;
            if (result.outcome == CliProcessOutcome::FailedToStart) {
                emit errorOccurred(tr("Could not start HID device enumeration"));
                return;
            }
            if (result.outcome == CliProcessOutcome::TimedOut) {
                emit errorOccurred(tr("HID device enumeration timed out"));
                return;
            }
            if (!result.succeeded()) {
                const auto detail = QString::fromLocal8Bit(result.standardError).trimmed();
                emit errorOccurred(detail.isEmpty() ? tr("HID device enumeration failed") : detail);
                return;
            }
            QJsonParseError parseError{};
            const QJsonDocument document = QJsonDocument::fromJson(result.standardOutput, &parseError);
            if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
                emit errorOccurred(tr("Could not parse HID device list: %1").arg(parseError.errorString()));
                return;
            }
            emit hidDevicesEnumerated(parseHidListJson(result.standardOutput));
        },
        kShortCliTimeoutMs);
    _hid_process = process;
    process->start(_cli_binary_path, {QStringLiteral("hid-list"), QStringLiteral("--json"),
                                      QStringLiteral("--timeout-ms"), QStringLiteral("250")});
}

void DaemonManager::queryConfiguredDevices() {
    if (_settings_process && _settings_process->state() != QProcess::NotRunning)
        return;
    if (_cli_binary_path.isEmpty())
        discoverCliBinaryPath();
    const QFileInfo binaryInfo(_cli_binary_path);
    if (!binaryInfo.exists() || !binaryInfo.isExecutable()) {
        emit errorOccurred(tr("Could not find an executable logi-flow-cli binary"));
        return;
    }

    auto* process = new CliProcessJob(
        this,
        [this](CliProcessResult result) {
            _settings_process = nullptr;
            if (result.outcome == CliProcessOutcome::FailedToStart) {
                emit errorOccurred(tr("Could not start CLI device settings query"));
                return;
            }
            if (result.outcome == CliProcessOutcome::TimedOut) {
                emit errorOccurred(tr("CLI device settings query timed out"));
                return;
            }
            if (!result.succeeded()) {
                const QString detail = QString::fromLocal8Bit(result.standardError).trimmed();
                emit errorOccurred(detail.isEmpty() ? tr("Could not read CLI device settings") : detail);
                return;
            }
            QString flowMousePath;
            QString keyboardPath;
            const QStringList lines = QString::fromLocal8Bit(result.standardOutput).split(QLatin1Char('\n'));
            for (const QString& line : lines) {
                if (line.startsWith(QStringLiteral("flowDevice.resolved="))) {
                    flowMousePath = line.mid(QStringLiteral("flowDevice.resolved=").size());
                    if (flowMousePath == QStringLiteral("missing"))
                        flowMousePath.clear();
                } else if (line.startsWith(QStringLiteral("keyboardDevice.resolved="))) {
                    keyboardPath = line.mid(QStringLiteral("keyboardDevice.resolved=").size());
                    if (keyboardPath == QStringLiteral("missing"))
                        keyboardPath.clear();
                }
            }
            emit configuredDevicesEnumerated(flowMousePath, keyboardPath);
        },
        kShortCliTimeoutMs);
    _settings_process = process;
    process->start(_cli_binary_path, {QStringLiteral("device"), QStringLiteral("show")});
}

void DaemonManager::addDevice(const QString& kind, const QString& path) {
    runDeviceCommand(QStringLiteral("add"), kind, path);
}

void DaemonManager::removeDevice(const QString& kind) {
    runDeviceCommand(QStringLiteral("remove"), kind, {});
}

void DaemonManager::runDeviceCommand(const QString& action, const QString& kind, const QString& path) {
    if (_device_command_process && _device_command_process->state() != QProcess::NotRunning) {
        emit deviceCommandFinished(action, kind, path, false, tr("Another device command is still running"));
        return;
    }
    if (_cli_binary_path.isEmpty())
        discoverCliBinaryPath();
    const QFileInfo binaryInfo(_cli_binary_path);
    if (!binaryInfo.exists() || !binaryInfo.isExecutable()) {
        emit deviceCommandFinished(action, kind, path, false, tr("Could not find an executable logi-flow-cli binary"));
        return;
    }

    auto* process = new CliProcessJob(
        this,
        [this, action, kind, path](CliProcessResult result) {
            _device_command_process = nullptr;
            if (result.outcome == CliProcessOutcome::FailedToStart) {
                emit deviceCommandFinished(action, kind, path, false,
                                           tr("Could not start logi-flow-cli device command"));
                return;
            }
            if (result.outcome == CliProcessOutcome::TimedOut) {
                emit deviceCommandFinished(action, kind, path, false, tr("logi-flow-cli device command timed out"));
                return;
            }
            const QByteArray output = result.standardOutput + result.standardError;
            emit deviceCommandFinished(action, kind, path, result.succeeded(),
                                       QString::fromLocal8Bit(output).trimmed());
        },
        kShortCliTimeoutMs);
    _device_command_process = process;

    QStringList arguments{QStringLiteral("device"),         action,
                          QStringLiteral("--kind"),         kind,
                          QStringLiteral("--control-port"), QString::number(_control_port)};
    if (!path.isEmpty())
        arguments << QStringLiteral("--path") << path;
    process->start(_cli_binary_path, arguments);
}

void DaemonManager::onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus) {
    Q_UNUSED(exitCode);
    Q_UNUSED(exitStatus);
    if (sender() != _daemon_process)
        return;
    QProcess* process = _daemon_process;
    _daemon_process = nullptr;
    if (process)
        process->deleteLater();
    emit daemonStopped();
}

void DaemonManager::onProcessError(QProcess::ProcessError error) {
    if (error == QProcess::FailedToStart) {
        QProcess* process = _daemon_process;
        _daemon_process = nullptr;
        emit errorOccurred(tr("Could not start logi-flow-cli daemon"));
        if (process)
            process->deleteLater();
        return;
    }
    emit errorOccurred(tr("The managed daemon process encountered an error"));
}

void DaemonManager::discoverCliBinaryPath() {
    const QString adjacent = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("logi-flow-cli"));
    if (QFileInfo(adjacent).isExecutable()) {
        _cli_binary_path = adjacent;
        return;
    }
    _cli_binary_path = QStandardPaths::findExecutable(QStringLiteral("logi-flow-cli"));
}

QVector<DaemonManager::HidDevice> DaemonManager::parseHidListJson(const QByteArray& json) {
    const QJsonDocument document = QJsonDocument::fromJson(json);
    QVector<HidDevice> devices;
    if (!document.isObject())
        return devices;
    const QJsonArray array = document.object().value(QStringLiteral("devices")).toArray();
    devices.reserve(array.size());
    for (const QJsonValue& value : array) {
        if (!value.isObject())
            continue;
        HidDevice device = parseHidDevice(value.toObject());
        if (!device.path.isEmpty())
            devices.append(std::move(device));
    }
    return devices;
}

DaemonManager::HidDevice DaemonManager::parseHidDevice(const QJsonObject& object) {
    HidDevice device;
    device.path = object.value(QStringLiteral("path")).toString();
    device.name = object.value(QStringLiteral("name")).toString();
    device.uniq = object.value(QStringLiteral("uniq")).toString();
    device.vendorId = object.value(QStringLiteral("vendorId")).toString().toLower();
    device.productId = object.value(QStringLiteral("productId")).toString().toLower();
    device.isLogitech = object.value(QStringLiteral("logitech")).toBool() || device.vendorId == QStringLiteral("046d");
    device.isMouse = inferIsMouse(device);
    device.isKeyboard = inferIsKeyboard(device);
    return device;
}

bool DaemonManager::inferIsMouse(const HidDevice& device) {
    const QString name = device.name.toLower();
    if (inferIsKeyboard(device))
        return false;
    static const QStringList mouseHints{
        QStringLiteral("mouse"),       QStringLiteral("trackball"), QStringLiteral("mx master"),
        QStringLiteral("mx anywhere"), QStringLiteral("m705"),      QStringLiteral("m720"),
        QStringLiteral("m650"),        QStringLiteral("lift"),      QStringLiteral("g pro")};
    return std::ranges::any_of(mouseHints, [&name](const QString& hint) { return name.contains(hint); });
}

bool DaemonManager::inferIsKeyboard(const HidDevice& device) {
    const QString name = device.name.toLower();
    static const QStringList keyboardHints{
        QStringLiteral("keyboard"), QStringLiteral("mx keys"),   QStringLiteral("craft"),
        QStringLiteral("k380"),     QStringLiteral("k400"),      QStringLiteral("k780"),
        QStringLiteral("k860"),     QStringLiteral("wave keys"), QStringLiteral("pop keys")};
    return std::ranges::any_of(keyboardHints, [&name](const QString& hint) { return name.contains(hint); });
}

}  // namespace logi::flow::ui
