#ifndef LOGI_DAEMON_H
#define LOGI_DAEMON_H

#include <QObject>
#include <QHostAddress>

namespace logi {

class DeviceManager;
class MarconiDiscovery;

/// Core daemon — orchestrates local Logitech device management and Flow.
class Daemon : public QObject {
    Q_OBJECT

public:
    explicit Daemon(const QHostAddress &marconiBindAddr = QHostAddress::AnyIPv4, QObject *parent = nullptr);
    ~Daemon();

    DeviceManager *deviceManager() const { return m_deviceManager; }
    MarconiDiscovery *marconiDiscovery() const { return m_marconiDiscovery; }

    bool start();
    void stop();

signals:
    void started();
    void stopped();

private:
    DeviceManager *m_deviceManager = nullptr;
    MarconiDiscovery *m_marconiDiscovery = nullptr;
    bool m_running = false;
};

} // namespace logi

#endif // LOGI_DAEMON_H
