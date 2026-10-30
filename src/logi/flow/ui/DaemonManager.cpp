#include "logi/flow/ui/DaemonManager.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QStringList>
#include <QTimer>

#include <algorithm>

namespace logi::flow::ui {

DaemonManager::DaemonManager(QObject* parent) : QObject(parent) {
    discoverCliBinaryPath();
}

DaemonManager::~DaemonManager() {
    if (m_hidProcess && m_hidProcess->state() != QProcess::NotRunning) {
        m_hidProcess->kill();
        m_hidProcess->waitForFinished(1000);
    }
    if (m_settingsProcess && m_settingsProcess->state() != QProcess::NotRunning) {
        m_settingsProcess->kill();
        m_settingsProcess->waitForFinished(1000);
    }
    if (m_deviceCommandProcess && m_deviceCommandProcess->state() != QProcess::NotRunning) {
        m_deviceCommandProcess->kill();
        m_deviceCommandProcess->waitForFinished(1000);
    }
    if (m_daemonProcess && m_daemonProcess->state() != QProcess::NotRunning) {
        m_daemonProcess->terminate();
        if (!m_daemonProcess->waitForFinished(2000)) {
            m_daemonProcess->kill();
            m_daemonProcess->waitForFinished(1000);
        }
    }
}

void DaemonManager::setCliBinaryPath(const QString& path) {
    m_cliBinaryPath = path;
}

QString DaemonManager::cliBinaryPath() const {
    return m_cliBinaryPath;
}

void DaemonManager::setControlPort(int port) {
    if (port > 0 && port <= 65535)
        m_controlPort = port;
}

int DaemonManager::controlPort() const {
    return m_controlPort;
}

void DaemonManager::probeDaemon() {
    QTcpSocket socket;
    socket.connectToHost(QStringLiteral("127.0.0.1"), static_cast<quint16>(m_controlPort));
    m_lastProbeReachable = socket.waitForConnected(300);
    if (m_lastProbeReachable) {
        // Probe liveness without requesting state. Status/pull are non-consuming;
        // clipboard acknowledgement is an explicit, separate command.
        socket.write("__healthcheck__\n");
        socket.waitForBytesWritten(100);
        socket.waitForReadyRead(100);
        socket.disconnectFromHost();
    }
    emit daemonReachable(m_lastProbeReachable);
}

void DaemonManager::ensureDaemonRunning() {
    if (ownsDaemon())
        return;

    probeDaemon();
    if (m_lastProbeReachable) {
        emit daemonStarted();
        return;
    }

    if (m_cliBinaryPath.isEmpty())
        discoverCliBinaryPath();
    const QFileInfo binaryInfo(m_cliBinaryPath);
    if (!binaryInfo.exists() || !binaryInfo.isExecutable()) {
        emit errorOccurred(tr("Could not find an executable logi-flow-cli binary"));
        return;
    }

    auto* process = new QProcess(this);
    m_daemonProcess = process;
    // The UI reads state over TCP; it does not display the daemon's stdout/stderr.
    // Do not retain an unbounded lifetime of child output in QProcess buffers.
    process->setStandardOutputFile(QProcess::nullDevice());
    process->setStandardErrorFile(QProcess::nullDevice());
    connect(process, &QProcess::started, this, &DaemonManager::daemonStarted);
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            &DaemonManager::onProcessFinished);
    connect(process, &QProcess::errorOccurred, this, &DaemonManager::onProcessError);

    // Let the CLI resolve the saved mouse by stable identity.
    QStringList arguments{QStringLiteral("daemon"), QStringLiteral("--forever"),
                          QStringLiteral("--control-port"), QString::number(m_controlPort)};
    process->start(m_cliBinaryPath, arguments);
}

void DaemonManager::stopDaemon() {
    if (!ownsDaemon())
        return;
    m_daemonProcess->terminate();
    QProcess* process = m_daemonProcess;
    QTimer::singleShot(2000, process, [process]() {
        if (process->state() != QProcess::NotRunning)
            process->kill();
    });
}

bool DaemonManager::ownsDaemon() const {
    return m_daemonProcess != nullptr && m_daemonProcess->state() != QProcess::NotRunning;
}

void DaemonManager::enumerateHidDevices() {
    if (m_hidProcess && m_hidProcess->state() != QProcess::NotRunning)
        return;
    if (m_cliBinaryPath.isEmpty())
        discoverCliBinaryPath();
    const QFileInfo binaryInfo(m_cliBinaryPath);
    if (!binaryInfo.exists() || !binaryInfo.isExecutable()) {
        emit errorOccurred(tr("Could not find an executable logi-flow-cli binary"));
        return;
    }

    auto* process = new QProcess(this);
    m_hidProcess = process;
    connect(process, &QProcess::readyReadStandardOutput, this, [process]() {
        process->setProperty("stdout", process->property("stdout").toByteArray() + process->readAllStandardOutput());
    });
    connect(process, &QProcess::readyReadStandardError, this, [process]() {
        process->setProperty("stderr", process->property("stderr").toByteArray() + process->readAllStandardError());
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, process](int exitCode, QProcess::ExitStatus exitStatus) {
                const QByteArray stdoutData = process->property("stdout").toByteArray() + process->readAllStandardOutput();
                const QByteArray stderrData = process->property("stderr").toByteArray() + process->readAllStandardError();
                m_hidProcess = nullptr;
                process->deleteLater();
                if (exitStatus != QProcess::NormalExit || exitCode != 0) {
                    emit errorOccurred(QString::fromLocal8Bit(stderrData).trimmed().isEmpty()
                                           ? tr("HID device enumeration failed")
                                           : QString::fromLocal8Bit(stderrData).trimmed());
                    return;
                }
                QJsonParseError parseError{};
                const QJsonDocument document = QJsonDocument::fromJson(stdoutData, &parseError);
                if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
                    emit errorOccurred(tr("Could not parse HID device list: %1").arg(parseError.errorString()));
                    return;
                }
                emit hidDevicesEnumerated(parseHidListJson(stdoutData));
            });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            m_hidProcess = nullptr;
            emit errorOccurred(tr("Could not start HID device enumeration"));
            process->deleteLater();
        }
    });
    process->start(m_cliBinaryPath,
                   {QStringLiteral("hid-list"), QStringLiteral("--json"), QStringLiteral("--timeout-ms"),
                    QStringLiteral("250")});
}

void DaemonManager::queryConfiguredDevices() {
    if (m_settingsProcess && m_settingsProcess->state() != QProcess::NotRunning)
        return;
    if (m_cliBinaryPath.isEmpty())
        discoverCliBinaryPath();
    const QFileInfo binaryInfo(m_cliBinaryPath);
    if (!binaryInfo.exists() || !binaryInfo.isExecutable()) {
        emit errorOccurred(tr("Could not find an executable logi-flow-cli binary"));
        return;
    }

    auto* process = new QProcess(this);
    m_settingsProcess = process;
    connect(process, &QProcess::readyReadStandardOutput, this, [process]() {
        process->setProperty("stdout", process->property("stdout").toByteArray() + process->readAllStandardOutput());
    });
    connect(process, &QProcess::readyReadStandardError, this, [process]() {
        process->setProperty("stderr", process->property("stderr").toByteArray() + process->readAllStandardError());
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, process](int exitCode, QProcess::ExitStatus exitStatus) {
                const QByteArray stdoutData = process->property("stdout").toByteArray() + process->readAllStandardOutput();
                const QByteArray stderrData = process->property("stderr").toByteArray() + process->readAllStandardError();
                m_settingsProcess = nullptr;
                process->deleteLater();
                if (exitStatus != QProcess::NormalExit || exitCode != 0) {
                    const QString detail = QString::fromLocal8Bit(stderrData).trimmed();
                    emit errorOccurred(detail.isEmpty() ? tr("Could not read CLI device settings") : detail);
                    return;
                }

                QString flowMousePath;
                QString keyboardPath;
                const QStringList lines = QString::fromLocal8Bit(stdoutData).split(QLatin1Char('\n'));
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
            });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        m_settingsProcess = nullptr;
        process->deleteLater();
        emit errorOccurred(tr("Could not start CLI device settings query"));
    });
    process->start(m_cliBinaryPath, {QStringLiteral("device"), QStringLiteral("show")});
}

void DaemonManager::addDevice(const QString& kind, const QString& path) {
    runDeviceCommand(QStringLiteral("add"), kind, path);
}

void DaemonManager::removeDevice(const QString& kind) {
    runDeviceCommand(QStringLiteral("remove"), kind, {});
}

void DaemonManager::runDeviceCommand(const QString& action, const QString& kind, const QString& path) {
    if (m_deviceCommandProcess && m_deviceCommandProcess->state() != QProcess::NotRunning) {
        emit deviceCommandFinished(action, kind, path, false, tr("Another device command is still running"));
        return;
    }
    if (m_cliBinaryPath.isEmpty())
        discoverCliBinaryPath();
    const QFileInfo binaryInfo(m_cliBinaryPath);
    if (!binaryInfo.exists() || !binaryInfo.isExecutable()) {
        emit deviceCommandFinished(action, kind, path, false,
                                   tr("Could not find an executable logi-flow-cli binary"));
        return;
    }

    auto* process = new QProcess(this);
    m_deviceCommandProcess = process;
    connect(process, &QProcess::readyReadStandardOutput, this, [process]() {
        process->setProperty("stdout", process->property("stdout").toByteArray() + process->readAllStandardOutput());
    });
    connect(process, &QProcess::readyReadStandardError, this, [process]() {
        process->setProperty("stderr", process->property("stderr").toByteArray() + process->readAllStandardError());
    });
    connect(process, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, process, action, kind, path](int exitCode, QProcess::ExitStatus exitStatus) {
                QByteArray output = process->property("stdout").toByteArray() + process->readAllStandardOutput();
                output += process->property("stderr").toByteArray() + process->readAllStandardError();
                m_deviceCommandProcess = nullptr;
                process->deleteLater();
                emit deviceCommandFinished(action, kind, path,
                                           exitStatus == QProcess::NormalExit && exitCode == 0,
                                           QString::fromLocal8Bit(output).trimmed());
            });
    connect(process, &QProcess::errorOccurred, this, [this, process, action, kind, path](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        m_deviceCommandProcess = nullptr;
        process->deleteLater();
        emit deviceCommandFinished(action, kind, path, false, tr("Could not start logi-flow-cli device command"));
    });

    QStringList arguments{QStringLiteral("device"), action, QStringLiteral("--kind"), kind,
                          QStringLiteral("--control-port"), QString::number(m_controlPort)};
    if (!path.isEmpty())
        arguments << QStringLiteral("--path") << path;
    process->start(m_cliBinaryPath, arguments);
}

std::optional<QVector<DaemonManager::HidDevice>> DaemonManager::enumerateHidDevicesSync() {
    if (m_cliBinaryPath.isEmpty())
        discoverCliBinaryPath();
    const QFileInfo binaryInfo(m_cliBinaryPath);
    if (!binaryInfo.exists() || !binaryInfo.isExecutable())
        return std::nullopt;

    QProcess process;
    process.start(m_cliBinaryPath,
                  {QStringLiteral("hid-list"), QStringLiteral("--json"), QStringLiteral("--timeout-ms"),
                   QStringLiteral("250")});
    if (!process.waitForStarted(1000) || !process.waitForFinished(10000) || process.exitCode() != 0)
        return std::nullopt;
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(process.readAllStandardOutput(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return std::nullopt;
    return parseHidListJson(document.toJson(QJsonDocument::Compact));
}

void DaemonManager::onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus) {
    Q_UNUSED(exitCode);
    Q_UNUSED(exitStatus);
    QProcess* process = m_daemonProcess;
    m_daemonProcess = nullptr;
    if (process)
        process->deleteLater();
    emit daemonStopped();
}

void DaemonManager::onProcessError(QProcess::ProcessError error) {
    if (error == QProcess::FailedToStart) {
        QProcess* process = m_daemonProcess;
        m_daemonProcess = nullptr;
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
        m_cliBinaryPath = adjacent;
        return;
    }
    m_cliBinaryPath = QStandardPaths::findExecutable(QStringLiteral("logi-flow-cli"));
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
    static const QStringList mouseHints{QStringLiteral("mouse"), QStringLiteral("trackball"),
                                        QStringLiteral("mx master"), QStringLiteral("mx anywhere"),
                                        QStringLiteral("m705"), QStringLiteral("m720"), QStringLiteral("m650"),
                                        QStringLiteral("lift"), QStringLiteral("g pro")};
    return std::any_of(mouseHints.cbegin(), mouseHints.cend(), [&name](const QString& hint) {
        return name.contains(hint);
    });
}

bool DaemonManager::inferIsKeyboard(const HidDevice& device) {
    const QString name = device.name.toLower();
    static const QStringList keyboardHints{QStringLiteral("keyboard"), QStringLiteral("mx keys"),
                                           QStringLiteral("craft"), QStringLiteral("k380"), QStringLiteral("k400"),
                                           QStringLiteral("k780"), QStringLiteral("k860"), QStringLiteral("wave keys"),
                                           QStringLiteral("pop keys")};
    return std::any_of(keyboardHints.cbegin(), keyboardHints.cend(), [&name](const QString& hint) {
        return name.contains(hint);
    });
}

}  // namespace logi::flow::ui
