#ifndef LOGI_DEVICE_MANAGER_H
#define LOGI_DEVICE_MANAGER_H

#include <QObject>
#include <QList>
#include <QHash>
#include <QTimer>

namespace logi {

class HidppDevice;

/// Manages connected Logitech devices (USB Unifying/Bolt + Bluetooth).
class DeviceManager : public QObject {
    Q_OBJECT

public:
    explicit DeviceManager(QObject *parent = nullptr);
    ~DeviceManager();

    bool start();
    void stop();

    QList<HidppDevice*> devices() const { return m_devices; }
    HidppDevice* deviceByPath(const QString &path) const;

public slots:
    void scanDevices();

signals:
    void deviceAdded(HidppDevice *device);
    void deviceRemoved(HidppDevice *device);

private slots:
    void onDeviceRemoved();

private:
    QList<HidppDevice*> m_devices;
    QHash<QString, HidppDevice*> m_deviceByPath;
    QTimer m_scanTimer;
    bool m_running = false;
};

} // namespace logi

#endif // LOGI_DEVICE_MANAGER_H