#include "daemon/Daemon.h"
#include "daemon/DeviceManager.h"
#include "daemon/MarconiDiscovery.h"

#include <QDebug>

namespace logi {

Daemon::Daemon(const QHostAddress &marconiBindAddr, QObject *parent)
    : QObject(parent)
{
    m_deviceManager = new DeviceManager(this);
    m_marconiDiscovery = new MarconiDiscovery(marconiBindAddr, this);
}

Daemon::~Daemon() = default;

bool Daemon::start()
{
    if (m_running) return true;

    if (!m_deviceManager->start()) {
        qWarning() << "Failed to start device manager";
        return false;
    }

    if (!m_marconiDiscovery->start()) {
        qWarning() << "Failed to start Marconi discovery listener" << m_marconiDiscovery->lastError();
        // Keep running: local device support is still useful even if UDP/59870 is occupied.
    }

    m_running = true;
    emit started();
    qInfo() << "Logi Flow daemon started";
    return true;
}

void Daemon::stop()
{
    if (!m_running) return;

    m_marconiDiscovery->stop();
    m_deviceManager->stop();

    m_running = false;
    emit stopped();
    qInfo() << "Logi Flow daemon stopped";
}

} // namespace logi
