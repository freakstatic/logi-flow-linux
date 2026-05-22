#ifndef LOGI_HIDPP_DEVICE_H
#define LOGI_HIDPP_DEVICE_H

#include <QObject>
#include <QString>
#include <QHash>
#include <QSocketNotifier>
#include <vector>

namespace logi {

/// HID++ protocol constants
namespace Hidpp {
    constexpr uint16_t VENDOR_LOGITECH = 0x046d;

    // Message types (byte 0 bits 4-7)
    constexpr uint8_t MSG_TYPE_SHORT = 0x10;  // 4-byte payload (HID++ 1.0)
    constexpr uint8_t MSG_TYPE_LONG  = 0x11;  // 16-byte payload (HID++ 2.0)

    // Device index
    constexpr uint8_t DEVICE_IDX_RECEIVER = 0xFF;
    constexpr uint8_t DEVICE_IDX_1 = 0x01;
    constexpr uint8_t DEVICE_IDX_2 = 0x02;
    constexpr uint8_t DEVICE_IDX_3 = 0x03;

    // HID++ 2.0 feature IDs relevant to Flow
    constexpr uint16_t FEATURE_ROOT          = 0x0000;
    constexpr uint16_t FEATURE_FEATURE_SET   = 0x0001;
    constexpr uint16_t FEATURE_DEVICE_NAME   = 0x0005;
    constexpr uint16_t FEATURE_DEVICE_INFO   = 0x0003;
    constexpr uint16_t FEATURE_CHANGE_HOST   = 0x1814;
    constexpr uint16_t FEATURE_HOSTS_INFOS   = 0x1815;
    constexpr uint16_t FEATURE_BATTERY       = 0x1000;

    // Feature function offsets
    namespace ChangeHost {
        constexpr uint8_t FN_GET_HOST_INFO      = 0x00;
        constexpr uint8_t FN_SET_CURRENT_HOST   = 0x10;
        constexpr uint8_t FN_GET_COOKIES        = 0x20;
    }

    namespace HostsInfos {
        constexpr uint8_t FN_GET_HOST_NAMES     = 0x00;
        constexpr uint8_t FN_SET_HOST_NAME      = 0x10;
        constexpr uint8_t FN_GET_HOST_BLE       = 0x20;
        constexpr uint8_t FN_REMOVE_HOST        = 0x30;
        constexpr uint8_t FN_GET_HOST_LAYOUT    = 0x40;
    }
}

/// A single registered HID++ 2.0 feature
struct HidppFeature {
    uint16_t featureId = 0;
    uint8_t  featureIndex = 0;  // position in feature set (0=ROOT, 1=FEATURE_SET, ...)
    uint8_t  version = 0;
    bool     hidden = false;
};

/// Represents a single Logitech HID++ device (via hidraw).
class HidppDevice : public QObject {
    Q_OBJECT

public:
    explicit HidppDevice(const QString &hidrawPath, QObject *parent = nullptr);
    ~HidppDevice();

    bool open();
    void close();
    bool isOpen() const { return m_fd >= 0; }

    bool isLogitech() const { return m_isLogitech; }
    QString hidrawPath() const { return m_hidrawPath; }
    QString name() const { return m_name; }
    uint16_t productId() const { return m_productId; }
    uint16_t vendorId() const { return m_vendorId; }
    int hidppVersion() const { return m_hidppVersion; }
    uint8_t deviceIndex() const { return m_deviceIndex; }
    uint32_t serialNumber() const { return m_serialNumber; }

    /// Feature registry access
    bool hasFeature(uint16_t featureId) const;
    uint8_t featureIndex(uint16_t featureId) const;
    const HidppFeature& getFeature(uint16_t featureId) const;
    const QHash<uint16_t, HidppFeature>& features() const { return m_features; }

    /// HID++ 2.0 commands
    bool requestRootFeature();
    bool requestFeatureSet();
    bool requestDeviceName();
    bool requestChangeHostInfo();
    bool requestHostsInfo();

    /// ChangeHost: get number of hosts, current host, flags
    struct HostInfo {
        int numHosts = 0;
        int currentHost = 0;
        int flags = 0;
    };
    HostInfo getChangeHostInfo();
    bool setCurrentHost(int hostIndex);

    /// HostsInfos: get host names
    struct HostEntry {
        int channel = 0;
        QString name;
        bool connected = false;
        bool paired = false;
    };
    QList<HostEntry> getHostsInfo();

    /// Send a raw HID++ 2.0 long message
    bool sendHidppLong(uint8_t deviceIdx, uint8_t featureIdx, uint8_t function,
                       const std::vector<uint8_t> &params = {});

    /// Send and wait for response
    QByteArray sendAndReceive(uint8_t deviceIdx, uint8_t featureIdx, uint8_t function,
                              const std::vector<uint8_t> &params = {}, int timeoutMs = 2000);

signals:
    void disconnected();
    void featureSetReceived();
    void hostInfoReceived(const HostInfo &info);
    void hostsInfoReceived(const QList<HostEntry> &hosts);
    void hidppNotification(const QByteArray &data);

private slots:
    void onReadyRead();

private:
    bool readDeviceInfo();
    bool probeHidpp();
    QByteArray readResponse(int timeoutMs);

    QString m_hidrawPath;
    QString m_name;
    uint16_t m_vendorId = 0;
    uint16_t m_productId = 0;
    uint32_t m_serialNumber = 0;
    int m_hidppVersion = 0;
    uint8_t m_deviceIndex = 0;
    bool m_isLogitech = false;
    int m_fd = -1;

    QHash<uint16_t, HidppFeature> m_features;  // featureId -> feature
    QHash<uint8_t, uint16_t> m_featureByIndex; // featureIndex -> featureId

    QSocketNotifier *m_readNotifier = nullptr;
};

} // namespace logi

#endif // LOGI_HIDPP_DEVICE_H