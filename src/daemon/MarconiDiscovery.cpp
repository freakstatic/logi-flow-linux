#include "daemon/MarconiDiscovery.h"

#include <QDebug>
#include <QNetworkDatagram>
#include <QUdpSocket>

namespace logi {

namespace {

// Offsets into the thekogans encrypted packet frame. The first 32 bytes are the
// thekogans SymmetricKey ID, not a fixed Marconi magic value.
constexpr int kKeyIdOffset = 0;
constexpr int kKeyIdSize = 32;
constexpr int kFrameLengthOffset = 32;
constexpr int kIvLengthOffset = 36;
constexpr int kCiphertextLengthOffset = 38;
constexpr int kMacLengthOffset = 42;
constexpr int kNonceOffset = 44;
constexpr int kCipherOffset = 56;

} // namespace

MarconiDiscovery::MarconiDiscovery(const QHostAddress &bindAddr, QObject *parent)
    : QObject(parent)
    , m_bindAddr(bindAddr)
{
    qRegisterMetaType<logi::MarconiDiscovery::PacketInfo>("logi::MarconiDiscovery::PacketInfo");
}

MarconiDiscovery::~MarconiDiscovery()
{
    stop();
}

bool MarconiDiscovery::start()
{
    if (m_running) return true;

    m_socket = new QUdpSocket(this);
    connect(m_socket, &QUdpSocket::readyRead, this, &MarconiDiscovery::onReadyRead);

    const auto flags = QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint;
    if (!m_socket->bind(m_bindAddr, DiscoveryPort, flags)) {
        m_lastError = tr("Failed to bind Marconi UDP discovery port %1: %2")
                          .arg(DiscoveryPort)
                          .arg(m_socket->errorString());
        qWarning() << m_lastError;
        emit errorOccurred(m_lastError);
        m_socket->deleteLater();
        m_socket = nullptr;
        return false;
    }

    m_bindAddress = QStringLiteral("%1:%2").arg(m_bindAddr.toString()).arg(DiscoveryPort);
    m_lastError.clear();
    m_running = true;

    qInfo() << "Marconi discovery listener started on" << m_bindAddress;
    emit started();
    return true;
}

void MarconiDiscovery::stop()
{
    if (!m_socket) {
        m_running = false;
        return;
    }

    m_socket->close();
    m_socket->deleteLater();
    m_socket = nullptr;
    m_running = false;
    m_bindAddress.clear();

    qInfo() << "Marconi discovery listener stopped";
    emit stopped();
}

void MarconiDiscovery::onReadyRead()
{
    while (m_socket && m_socket->hasPendingDatagrams()) {
        const QNetworkDatagram datagram = m_socket->receiveDatagram();
        const QByteArray payload = datagram.data();

        PacketInfo packet;
        packet.timestamp = QDateTime::currentDateTime();
        packet.sender = datagram.senderAddress();
        packet.senderPort = datagram.senderPort();
        packet.size = payload.size();
        packet.hasKnownHeader = hasKnownMarconiHeader(payload);
        packet.headerHex = spacedHex(payload.left(32), 32);
        packet.previewHex = spacedHex(payload, 96);
        decodeFrame(payload, packet);

        m_lastPacket = packet;
        ++m_packetCount;

        qInfo().noquote()
            << QStringLiteral("Marconi UDP #%1 from %2:%3 size=%4 marconi=%5 valid=%6")
                   .arg(m_packetCount)
                   .arg(packet.sender.toString())
                   .arg(packet.senderPort)
                   .arg(packet.size)
                   .arg(packet.hasKnownHeader ? QStringLiteral("yes") : QStringLiteral("no"))
                   .arg(packet.frameLooksValid ? QStringLiteral("valid") : QStringLiteral("unknown"))
            ;
        qInfo().noquote()
            << QStringLiteral("  frame: frameLen=%1 ivLen=%2 cipherLen=%3 macLen=%4")
                   .arg(packet.frameLength)
                   .arg(packet.ivLength)
                   .arg(packet.ciphertextLength)
                   .arg(packet.macLength)
            ;
        qInfo().noquote()
            << QStringLiteral("  crypto: keyId=%1 nonce=%2 tag=%3 cipherLen=%4")
                   .arg(QString::fromLatin1(packet.keyIdHex))
                   .arg(QString::fromLatin1(packet.nonceHex))
                   .arg(QString::fromLatin1(packet.tagHex))
                   .arg(packet.cipherLength)
            ;
        if (!packet.frameLooksValid)
            qInfo().noquote() << "  raw:" << packet.previewHex;
        else
            qInfo().noquote() << "  raw:" << spacedHex(payload, qMin(96, payload.size()));

        emit packetReceived(packet);

        // Deliberately no BeaconPacket reply yet: sending malformed discovery replies
        // could confuse Options+. The next protocol step is decoding the payload and
        // constructing a valid BeaconPacket.
    }
}

bool MarconiDiscovery::hasKnownMarconiHeader(const QByteArray &payload)
{
    // The first 32 bytes are a keyId/session key hash and vary per key.
    // Detect Marconi/thekogans packets by the stable encrypted frame structure:
    //   offset 32: u32be frameLength       (should be payload.size() - 36)
    //   offset 36: u16be ivLength          (observed 12)
    //   offset 38: u32be ciphertextLength  (payload minus headers and MAC)
    //   offset 42: u16be macLength         (observed 16)
    if (payload.size() < kCipherOffset)
        return false;

    const quint32 frameLen = readBe32(payload, kFrameLengthOffset);
    const quint16 ivLen = readBe16(payload, kIvLengthOffset);
    const quint32 ciphertextLen = readBe32(payload, kCiphertextLengthOffset);
    const quint16 macLen = readBe16(payload, kMacLengthOffset);

    const quint32 expectedFrameLen = static_cast<quint32>(payload.size() - 36);
    return frameLen == expectedFrameLen
        && ivLen > 0
        && macLen > 0
        && 8u + ivLen + ciphertextLen + macLen == frameLen
        && static_cast<quint32>(payload.size()) == 44u + ivLen + ciphertextLen + macLen;
}

quint16 MarconiDiscovery::readBe16(const QByteArray &payload, int offset)
{
    if (payload.size() < offset + 2) return 0;
    return (static_cast<quint8>(payload.at(offset)) << 8)
         |  static_cast<quint8>(payload.at(offset + 1));
}

quint32 MarconiDiscovery::readBe32(const QByteArray &payload, int offset)
{
    if (payload.size() < offset + 4) return 0;
    return (static_cast<quint32>(static_cast<quint8>(payload.at(offset))) << 24)
         | (static_cast<quint32>(static_cast<quint8>(payload.at(offset + 1))) << 16)
         | (static_cast<quint32>(static_cast<quint8>(payload.at(offset + 2))) << 8)
         |  static_cast<quint32>(static_cast<quint8>(payload.at(offset + 3)));
}

void MarconiDiscovery::decodeFrame(const QByteArray &payload, PacketInfo &packet)
{
    if (!packet.hasKnownHeader || payload.size() < kCipherOffset)
        return;

    packet.frameLength = readBe32(payload, kFrameLengthOffset);
    packet.ivLength = readBe16(payload, kIvLengthOffset);
    packet.ciphertextLength = readBe32(payload, kCiphertextLengthOffset);
    packet.macLength = readBe16(payload, kMacLengthOffset);

    packet.keyId = payload.mid(kKeyIdOffset, kKeyIdSize);
    packet.keyIdHex = spacedHex(packet.keyId, kKeyIdSize);
    packet.nonceHex = spacedHex(payload.mid(kNonceOffset, packet.ivLength), packet.ivLength);
    packet.cipherLength = packet.ciphertextLength;

    const int tagOffset = kCipherOffset + static_cast<int>(packet.ciphertextLength);
    packet.tagHex = spacedHex(payload.mid(tagOffset, packet.macLength), packet.macLength);

    // Raw hex previews for debugging.
    packet.frameHeaderHex = spacedHex(payload.mid(kFrameLengthOffset, 12), 12);
    packet.cipherPreviewHex = spacedHex(
        payload.mid(kCipherOffset, qMin<qsizetype>(32, payload.size() - kCipherOffset)),
        32);

    packet.frameLooksValid =
        payload.size() >= kCipherOffset
        && packet.frameLength == static_cast<quint32>(payload.size() - 36)
        && packet.ivLength > 0
        && packet.macLength > 0
        && 8u + packet.ivLength + packet.ciphertextLength + packet.macLength == packet.frameLength
        && static_cast<quint32>(payload.size()) == 44u + packet.ivLength + packet.ciphertextLength + packet.macLength;
}

QByteArray MarconiDiscovery::spacedHex(const QByteArray &data, int maxBytes)
{
    const QByteArray hex = data.left(maxBytes).toHex(' ');
    if (data.size() > maxBytes)
        return hex + QByteArrayLiteral(" ...");
    return hex;
}

} // namespace logi