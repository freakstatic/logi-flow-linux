#ifndef LOGI_MARCONI_DISCOVERY_H
#define LOGI_MARCONI_DISCOVERY_H

#include <QObject>
#include <QHostAddress>
#include <QDateTime>

class QUdpSocket;

namespace logi {

/// Passive listener for Logitech Flow/Marconi LAN discovery.
///
/// Official Logi Options+ broadcasts Flow discovery packets to UDP/59870.
/// This class binds that port, records incoming packets, and provides the
/// foundation for implementing BeaconPacket responses once the binary packet
/// layout is fully decoded.
///
/// Wire format (thekogans encrypted packet frame), as observed in
/// Windows↔Windows Flow pairing captures and verified by AES-GCM decryption:
///
///   [0..31]  32B keyId/session key hash used to select the SymmetricKey
///   [32..35] u32be frameLength = total_size - 36
///   [36..37] u16be ivLength  (observed 0x000c = 12)
///   [38..41] u32be ciphertextLength
///   [42..43] u16be macLength (observed 0x0010 = 16)
///   [44..55]  12B AES-GCM nonce/IV
///   [56..]    encrypted payload (ciphertextLength bytes)
///   [end-16]  AES-GCM auth tag/MAC
///
/// Decrypted plaintext structure:
///   [0]       u8 randomLength
///   [1]       u8 flags (FLAGS_SESSION_HEADER=1, FLAGS_COMPRESSED=2)
///   [2..2+randomLength] random padding
///   if FLAGS_SESSION_HEADER:
///     session header (24 bytes: 16B session ID + 8B sequence number)
///   packet data (thekogans Packet: 4B magic + var id + 2B version + var size + payload)
class MarconiDiscovery : public QObject {
    Q_OBJECT

public:
    static constexpr quint16 DiscoveryPort = 59870;

    /// Legacy first-seen bootstrap keyId value; retained only for reference.
    /// Do not use as a fixed magic header.
    static constexpr const char *kMagicHex =
        "e5b4b2fb472f6a8b1649e236edf9222efba2dd52fb61ea26688f4aaa517b882d";

    struct PacketInfo {
        QDateTime timestamp;
        QHostAddress sender;
        quint16 senderPort = 0;
        qsizetype size = 0;
        bool hasKnownHeader = false;
        bool frameLooksValid = false;

        // thekogans crypto frame fields
        quint32 frameLength = 0;
        quint16 ivLength = 0;
        quint32 ciphertextLength = 0;
        quint16 macLength = 0;

        // thekogans/session crypto fields
        QByteArray keyId;           // 32-byte SHA-256 hash of the SymmetricKey used
        quint32 cipherLength = 0;   // encrypted payload bytes; should equal ciphertextLength

        // Raw hex previews
        QByteArray headerHex;
        QByteArray frameHeaderHex;
        QByteArray keyIdHex;
        QByteArray nonceHex;
        QByteArray tagHex;
        QByteArray cipherPreviewHex;
        QByteArray previewHex;
    };

    explicit MarconiDiscovery(const QHostAddress &bindAddr = QHostAddress::AnyIPv4, QObject *parent = nullptr);
    ~MarconiDiscovery() override;

    bool start();
    void stop();

    bool isRunning() const { return m_running; }
    QString bindAddress() const { return m_bindAddress; }
    QString lastError() const { return m_lastError; }
    quint64 packetCount() const { return m_packetCount; }
    PacketInfo lastPacket() const { return m_lastPacket; }

signals:
    void started();
    void stopped();
    void errorOccurred(const QString &message);
    void packetReceived(const logi::MarconiDiscovery::PacketInfo &packet);

private slots:
    void onReadyRead();

private:
    static bool hasKnownMarconiHeader(const QByteArray &payload);
    static quint16 readBe16(const QByteArray &payload, int offset);
    static quint32 readBe32(const QByteArray &payload, int offset);
    static void decodeFrame(const QByteArray &payload, PacketInfo &packet);
    static QByteArray spacedHex(const QByteArray &data, int maxBytes);

    QUdpSocket *m_socket = nullptr;
    bool m_running = false;
    QHostAddress m_bindAddr;
    QString m_bindAddress;
    QString m_lastError;
    quint64 m_packetCount = 0;
    PacketInfo m_lastPacket;
};

} // namespace logi

Q_DECLARE_METATYPE(logi::MarconiDiscovery::PacketInfo)

#endif // LOGI_MARCONI_DISCOVERY_H