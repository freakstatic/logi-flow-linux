#pragma once

#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QTcpSocket>
#include <QVector>

#include <optional>

namespace logi::flow::ui {

/// Manages the CLI daemon process and delegates persistent device configuration
/// to logi-flow-cli.
class DaemonManager : public QObject {
    Q_OBJECT

public:
    struct HidDevice {
        QString path;
        QString name;
        QString uniq;
        QString vendorId;
        QString productId;
        bool isLogitech = false;
        bool isMouse = false;
        bool isKeyboard = false;
    };

    explicit DaemonManager(QObject* parent = nullptr);
    ~DaemonManager() override;

    void setCliBinaryPath(const QString& path);
    QString cliBinaryPath() const;

    void setControlPort(int port);
    int controlPort() const;

    void probeDaemon();

    /// Starts the daemon only if it is not already reachable or owned.
    void ensureDaemonRunning();

    /// Stops the daemon only if this manager started it.
    void stopDaemon();

    bool ownsDaemon() const;

    void enumerateHidDevices();

    void queryConfiguredDevices();

    void addDevice(const QString& kind, const QString& path);
    void removeDevice(const QString& kind);

signals:
    void daemonReachable(bool reachable);

    /// Also emitted when a probe finds an externally started daemon.
    void daemonStarted();

    void daemonStopped();

    void hidDevicesEnumerated(const QVector<HidDevice>& devices);

    void configuredDevicesEnumerated(const QString& flowMousePath, const QString& keyboardPath);
    void deviceCommandFinished(const QString& action, const QString& kind, const QString& path, bool success,
                               const QString& output);

    void errorOccurred(const QString& message);

private slots:
    void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onProcessError(QProcess::ProcessError error);

private:
    QString _cli_binary_path;
    int _control_port = 59900;
    QProcess* _daemon_process = nullptr;
    QProcess* _hid_process = nullptr;
    QProcess* _settings_process = nullptr;
    QProcess* _device_command_process = nullptr;
    QPointer<QTcpSocket> _probe_socket;
    bool _start_after_probe = false;
    bool _last_probe_reachable = false;

    void startProbe(bool startIfUnreachable);
    void launchDaemonProcess();
    void discoverCliBinaryPath();
    void runDeviceCommand(const QString& action, const QString& kind, const QString& path);
    static QVector<HidDevice> parseHidListJson(const QByteArray& json);
    static HidDevice parseHidDevice(const QJsonObject& obj);
    static bool inferIsMouse(const HidDevice& dev);
    static bool inferIsKeyboard(const HidDevice& dev);
};

}  // namespace logi::flow::ui
