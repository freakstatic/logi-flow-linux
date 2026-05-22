#include "daemon/DeviceManager.h"
#include "protocols/HidppDevice.h"

#include <QDir>
#include <QDebug>

namespace logi {

static const char *HIDRAW_PATH = "/sys/class/hidraw";

DeviceManager::DeviceManager(QObject *parent)
    : QObject(parent)
{
    m_scanTimer.setInterval(5000);
    connect(&m_scanTimer, &QTimer::timeout, this, &DeviceManager::scanDevices);
}

DeviceManager::~DeviceManager()
{
    stop();
}

bool DeviceManager::start()
{
    if (m_running) return true;
    m_running = true;
    scanDevices();
    m_scanTimer.start();
    qInfo() << "Device manager started";
    return true;
}

void DeviceManager::stop()
{
    if (!m_running) return;
    m_scanTimer.stop();
    qDeleteAll(m_devices);
    m_devices.clear();
    m_deviceByPath.clear();
    m_running = false;
}

HidppDevice* DeviceManager::deviceByPath(const QString &path) const
{
    return m_deviceByPath.value(path);
}

void DeviceManager::scanDevices()
{
    QDir hidrawDir(HIDRAW_PATH);
    const auto entries = hidrawDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);

    QSet<QString> currentPaths;
    for (const auto &dev : m_devices)
        currentPaths.insert(dev->hidrawPath());

    for (const auto &entry : entries) {
        QString hidrawName = entry; // e.g. "hidraw0"
        QString devPath = QStringLiteral("/dev/%1").arg(hidrawName);

        if (currentPaths.contains(devPath))
            continue;

        // Check if this is a Logitech device by reading the device descriptor
        auto *device = new HidppDevice(devPath, this);
        if (device->isLogitech()) {
            if (device->open()) {
                m_devices.append(device);
                m_deviceByPath[devPath] = device;
                connect(device, &HidppDevice::disconnected, this, &DeviceManager::onDeviceRemoved);
                emit deviceAdded(device);
                qInfo() << "Found Logitech device:" << device->name() << "at" << devPath;
            } else {
                device->deleteLater();
            }
        } else {
            device->deleteLater();
        }
    }
}

void DeviceManager::onDeviceRemoved()
{
    auto *device = qobject_cast<HidppDevice*>(sender());
    if (!device) return;

    m_devices.removeOne(device);
    m_deviceByPath.remove(device->hidrawPath());
    emit deviceRemoved(device);
    device->deleteLater();
    qInfo() << "Device removed:" << device->name();
}

} // namespace logi