#include "protocols/HidppDevice.h"

#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSocketNotifier>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/hidraw.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <unistd.h>

namespace logi {

HidppDevice::HidppDevice(const QString &hidrawPath, QObject *parent)
    : QObject(parent)
    , m_hidrawPath(hidrawPath)
{
    readDeviceInfo();
}

HidppDevice::~HidppDevice()
{
    close();
}

bool HidppDevice::open()
{
    if (m_fd >= 0) return true;

    m_fd = ::open(m_hidrawPath.toUtf8().constData(), O_RDWR | O_NONBLOCK);
    if (m_fd < 0) {
        qWarning() << "Failed to open" << m_hidrawPath << strerror(errno);
        return false;
    }

    m_readNotifier = new QSocketNotifier(m_fd, QSocketNotifier::Read, this);
    connect(m_readNotifier, &QSocketNotifier::activated, this, &HidppDevice::onReadyRead);

    if (!probeHidpp()) {
        // Some Logitech devices only answer after user interaction or when opened via the
        // receiver path. Keep the device visible if it is Logitech; Flow work can still
        // target the HID++ pieces explicitly later.
        qInfo() << "Logitech hidraw opened, HID++ probing inconclusive:" << m_hidrawPath;
    }

    return true;
}

void HidppDevice::close()
{
    if (m_readNotifier) {
        m_readNotifier->setEnabled(false);
        m_readNotifier->deleteLater();
        m_readNotifier = nullptr;
    }

    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
        emit disconnected();
    }
}

bool HidppDevice::readDeviceInfo()
{
    const QString baseName = QFileInfo(m_hidrawPath).fileName();
    const QString sysfsDir = QStringLiteral("/sys/class/hidraw/%1/device").arg(baseName);

    QFile vidFile(sysfsDir + "/id/vendor");
    if (vidFile.open(QIODevice::ReadOnly)) {
        bool ok = false;
        m_vendorId = vidFile.readAll().trimmed().toUInt(&ok, 16);
        if (!ok) m_vendorId = 0;
    }

    QFile pidFile(sysfsDir + "/id/product");
    if (pidFile.open(QIODevice::ReadOnly)) {
        bool ok = false;
        m_productId = pidFile.readAll().trimmed().toUInt(&ok, 16);
        if (!ok) m_productId = 0;
    }

    QFile nameFile(sysfsDir + "/name");
    if (nameFile.open(QIODevice::ReadOnly)) {
        m_name = QString::fromUtf8(nameFile.readAll().trimmed());
    }

    // Most hidraw nodes do not expose device/id/vendor or device/name directly.
    // The reliable source is uevent, e.g.:
    //   HID_ID=0003:0000046D:0000C548
    //   HID_NAME=Logitech USB Receiver
    //   HID_UNIQ=42-c4-57-36
    QFile ueventFile(sysfsDir + "/uevent");
    if (ueventFile.open(QIODevice::ReadOnly)) {
        const QString uevent = QString::fromUtf8(ueventFile.readAll());
        const QRegularExpression hidIdRe(QStringLiteral("^HID_ID=[^:]+:([0-9A-Fa-f]+):([0-9A-Fa-f]+)$"),
                                         QRegularExpression::MultilineOption);
        const auto hidId = hidIdRe.match(uevent);
        if (hidId.hasMatch()) {
            bool okVid = false;
            bool okPid = false;
            m_vendorId = hidId.captured(1).toUInt(&okVid, 16);
            m_productId = hidId.captured(2).toUInt(&okPid, 16);
            if (!okVid) m_vendorId = 0;
            if (!okPid) m_productId = 0;
        }

        if (m_name.isEmpty()) {
            const QRegularExpression nameRe(QStringLiteral("^HID_NAME=(.*)$"),
                                            QRegularExpression::MultilineOption);
            const auto name = nameRe.match(uevent);
            if (name.hasMatch())
                m_name = name.captured(1).trimmed();
        }

        const QRegularExpression uniqRe(QStringLiteral("^HID_UNIQ=([0-9A-Fa-f:-]+)$"),
                                        QRegularExpression::MultilineOption);
        const auto uniq = uniqRe.match(uevent);
        if (uniq.hasMatch()) {
            const QString hex = uniq.captured(1).remove('-').remove(':');
            bool ok = false;
            m_serialNumber = hex.toUInt(&ok, 16);
            if (!ok) m_serialNumber = 0;
        }
    }

    m_isLogitech = (m_vendorId == Hidpp::VENDOR_LOGITECH);
    return m_isLogitech;
}

bool HidppDevice::probeHidpp()
{
    if (m_fd < 0) return false;

    // ROOT/feature 0x0000 is always feature index 0 in HID++ 2.x.
    m_features.insert(Hidpp::FEATURE_ROOT, HidppFeature{Hidpp::FEATURE_ROOT, 0, 0, false});
    m_featureByIndex.insert(0, Hidpp::FEATURE_ROOT);

    const QByteArray response = sendAndReceive(Hidpp::DEVICE_IDX_RECEIVER, 0x00, 0x00, {}, 250);
    if (!response.isEmpty()) {
        m_hidppVersion = 2;
        requestFeatureSet();
        requestDeviceName();
        return true;
    }

    return false;
}

bool HidppDevice::hasFeature(uint16_t featureId) const
{
    return m_features.contains(featureId);
}

uint8_t HidppDevice::featureIndex(uint16_t featureId) const
{
    return m_features.value(featureId).featureIndex;
}

const HidppFeature& HidppDevice::getFeature(uint16_t featureId) const
{
    static const HidppFeature missing{};
    auto it = m_features.constFind(featureId);
    return it == m_features.constEnd() ? missing : it.value();
}

bool HidppDevice::requestRootFeature()
{
    return !sendAndReceive(Hidpp::DEVICE_IDX_RECEIVER, 0x00, 0x00, {}, 500).isEmpty();
}

bool HidppDevice::requestFeatureSet()
{
    // Feature 0x0001 is normally discovered from ROOT getFeature, but pre-registering
    // it keeps the early Flow scaffolding usable until full feature enumeration lands.
    m_features.insert(Hidpp::FEATURE_FEATURE_SET, HidppFeature{Hidpp::FEATURE_FEATURE_SET, 1, 0, false});
    m_featureByIndex.insert(1, Hidpp::FEATURE_FEATURE_SET);

    // Best-effort register the two Flow-relevant features. Unsupported devices simply
    // fail later when the command is sent.
    m_features.insert(Hidpp::FEATURE_CHANGE_HOST, HidppFeature{Hidpp::FEATURE_CHANGE_HOST, 0, 0, false});
    m_features.insert(Hidpp::FEATURE_HOSTS_INFOS, HidppFeature{Hidpp::FEATURE_HOSTS_INFOS, 0, 0, false});

    emit featureSetReceived();
    return true;
}

bool HidppDevice::requestDeviceName()
{
    if (!m_name.isEmpty()) return true;
    return false;
}

bool HidppDevice::requestChangeHostInfo()
{
    const HostInfo info = getChangeHostInfo();
    if (info.numHosts <= 0) return false;
    emit hostInfoReceived(info);
    return true;
}

bool HidppDevice::requestHostsInfo()
{
    const QList<HostEntry> hosts = getHostsInfo();
    if (hosts.isEmpty()) return false;
    emit hostsInfoReceived(hosts);
    return true;
}

HidppDevice::HostInfo HidppDevice::getChangeHostInfo()
{
    HostInfo info;
    const uint8_t idx = featureIndex(Hidpp::FEATURE_CHANGE_HOST);
    if (idx == 0) return info;

    const QByteArray response = sendAndReceive(Hidpp::DEVICE_IDX_RECEIVER, idx,
                                               Hidpp::ChangeHost::FN_GET_HOST_INFO, {}, 500);
    if (response.size() >= 7) {
        // HID++ response params start at byte 4 for report 0x11.
        info.numHosts = static_cast<uint8_t>(response.at(4));
        info.currentHost = static_cast<uint8_t>(response.at(5));
        info.flags = static_cast<uint8_t>(response.at(6));
    }
    return info;
}

bool HidppDevice::setCurrentHost(int hostIndex)
{
    const uint8_t idx = featureIndex(Hidpp::FEATURE_CHANGE_HOST);
    if (idx == 0 || hostIndex < 0 || hostIndex > 255) return false;

    const QByteArray response = sendAndReceive(Hidpp::DEVICE_IDX_RECEIVER, idx,
                                               Hidpp::ChangeHost::FN_SET_CURRENT_HOST,
                                               {static_cast<uint8_t>(hostIndex)}, 1000);
    return !response.isEmpty();
}

QList<HidppDevice::HostEntry> HidppDevice::getHostsInfo()
{
    QList<HostEntry> hosts;
    const HostInfo info = getChangeHostInfo();
    for (int i = 0; i < info.numHosts; ++i) {
        HostEntry host;
        host.channel = i;
        host.connected = (i == info.currentHost);
        host.paired = true;
        host.name = tr("Host %1").arg(i + 1);
        hosts.append(host);
    }
    return hosts;
}

bool HidppDevice::sendHidppLong(uint8_t deviceIdx, uint8_t featureIdx, uint8_t function,
                                const std::vector<uint8_t> &params)
{
    if (m_fd < 0) return false;

    unsigned char report[20] = {};
    report[0] = Hidpp::MSG_TYPE_LONG;
    report[1] = deviceIdx;
    report[2] = featureIdx;
    report[3] = function;

    const size_t copyLen = std::min<size_t>(params.size(), sizeof(report) - 4);
    std::copy_n(params.begin(), copyLen, report + 4);

    const ssize_t written = ::write(m_fd, report, sizeof(report));
    if (written < 0) {
        qWarning() << "Failed to write HID++ report to" << m_hidrawPath << strerror(errno);
        return false;
    }
    return written == static_cast<ssize_t>(sizeof(report));
}

QByteArray HidppDevice::sendAndReceive(uint8_t deviceIdx, uint8_t featureIdx, uint8_t function,
                                       const std::vector<uint8_t> &params, int timeoutMs)
{
    if (!sendHidppLong(deviceIdx, featureIdx, function, params))
        return {};
    return readResponse(timeoutMs);
}

QByteArray HidppDevice::readResponse(int timeoutMs)
{
    if (m_fd < 0) return {};

    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(m_fd, &rfds);

    timeval tv{};
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;

    const int ready = ::select(m_fd + 1, &rfds, nullptr, nullptr, &tv);
    if (ready <= 0) return {};

    unsigned char buf[64] = {};
    const ssize_t n = ::read(m_fd, buf, sizeof(buf));
    if (n <= 0) return {};

    return QByteArray(reinterpret_cast<const char*>(buf), static_cast<int>(n));
}

void HidppDevice::onReadyRead()
{
    if (m_fd < 0) return;

    unsigned char buf[64] = {};
    const ssize_t n = ::read(m_fd, buf, sizeof(buf));
    if (n <= 0) return;

    emit hidppNotification(QByteArray(reinterpret_cast<const char*>(buf), static_cast<int>(n)));
}

} // namespace logi
