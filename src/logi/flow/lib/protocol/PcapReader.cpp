// SPDX-License-Identifier: GPL-2.0-or-later

#include "logi/flow/lib/protocol/FlowProtocolInternal.hpp"
#include "logi/flow/lib/protocol/MarconiCrypto.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <optional>
#include <span>
#include <sstream>
#include <string_view>

namespace logi::flow::lib {
namespace {

using ByteSpan = std::span<const unsigned char>;

ByteSpan asBytes(std::string_view data) noexcept {
    return {reinterpret_cast<const unsigned char*>(data.data()), data.size()};
}

std::uint16_t be16(std::string_view data, std::size_t offset) noexcept {
    const auto bytes = asBytes(data);
    return (static_cast<std::uint16_t>(bytes[offset]) << 8) | static_cast<std::uint16_t>(bytes[offset + 1]);
}

std::uint32_t be32(std::string_view data, std::size_t offset) noexcept {
    const auto bytes = asBytes(data);
    return (static_cast<std::uint32_t>(bytes[offset]) << 24) | (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) | static_cast<std::uint32_t>(bytes[offset + 3]);
}

std::uint32_t read32(std::string_view data, std::size_t offset, bool littleEndian) noexcept {
    if (littleEndian) {
        const auto bytes = asBytes(data);
        return static_cast<std::uint32_t>(bytes[offset]) | (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
               (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
               (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
    }
    return be32(data, offset);
}

Bytes slice(std::string_view data, std::size_t offset, std::size_t length = std::string_view::npos) {
    if (offset >= data.size())
        return {};
    return Bytes(data.substr(offset, length));
}

std::string makeIpString(std::string_view packet, std::size_t offset) {
    std::ostringstream out;
    out << static_cast<unsigned>(byteAt(packet, offset)) << '.' << static_cast<unsigned>(byteAt(packet, offset + 1))
        << '.' << static_cast<unsigned>(byteAt(packet, offset + 2)) << '.'
        << static_cast<unsigned>(byteAt(packet, offset + 3));
    return out.str();
}

bool extractIpPayload(std::string_view packet, PcapPacket* out) {
    if (!out)
        return false;

    std::optional<std::size_t> ipOffset;
    if (packet.size() >= 34 && be16(packet, 12) == 0x0800) {
        ipOffset = 14;
    } else if (packet.size() >= 20) {
        // PktMon pcapng exports can wrap the original Ethernet/IP frame inside
        // a synthetic Ethernet frame with an unknown ethertype. Scan the early
        // bytes for a plausible IPv4 header instead of requiring ethertype
        // 0x0800 at byte 12.
        const auto scanLimit = std::min<std::size_t>(packet.size() - 20, 96);
        for (std::size_t offset = 0; offset <= scanLimit; ++offset) {
            const auto versionIhl = byteAt(packet, offset);
            if ((versionIhl >> 4) != 4)
                continue;
            const auto ihl = static_cast<std::size_t>(versionIhl & 0x0f) * 4;
            if (ihl < 20 || ihl > packet.size() - offset)
                continue;
            const auto totalLength = static_cast<std::size_t>(be16(packet, offset + 2));
            if (totalLength < ihl || totalLength > packet.size() - offset)
                continue;
            const auto protocol = byteAt(packet, offset + 9);
            if (protocol != 6 && protocol != 17)
                continue;
            ipOffset = offset;
            break;
        }
    }

    if (!ipOffset.has_value())
        return false;

    const auto versionIhl = byteAt(packet, ipOffset.value());
    if ((versionIhl >> 4) != 4)
        return false;

    const auto ihl = static_cast<std::size_t>(versionIhl & 0x0f) * 4;
    if (ihl < 20 || ihl > packet.size() - *ipOffset)
        return false;

    const auto totalLength = static_cast<std::size_t>(be16(packet, *ipOffset + 2));
    if (totalLength < ihl || totalLength > packet.size() - *ipOffset)
        return false;

    const auto protocol = byteAt(packet, ipOffset.value() + 9);
    const std::size_t bodyOffset = *ipOffset + ihl;
    const std::size_t bodyLength = totalLength - ihl;

    if (protocol == 17) {  // UDP
        if (bodyLength < 8)
            return false;
        const auto src = be16(packet, bodyOffset);
        const auto dst = be16(packet, bodyOffset + 2);
        const auto udpLength = static_cast<std::size_t>(be16(packet, bodyOffset + 4));
        if (udpLength < 8 || udpLength > bodyLength)
            return false;
        out->protocol = "udp";
        out->sourceAddress = makeIpString(packet, ipOffset.value() + 12);
        out->destinationAddress = makeIpString(packet, ipOffset.value() + 16);
        out->sourcePort = src;
        out->destinationPort = dst;
        out->payload = slice(packet, bodyOffset + 8, udpLength - 8);
        return true;
    }

    if (protocol == 6) {  // TCP
        if (bodyLength < 20)
            return false;
        const auto src = be16(packet, bodyOffset);
        const auto dst = be16(packet, bodyOffset + 2);
        const auto tcpHeaderLength = static_cast<std::size_t>((byteAt(packet, bodyOffset + 12) >> 4) & 0x0f) * 4;
        if (tcpHeaderLength < 20 || tcpHeaderLength > bodyLength)
            return false;
        out->protocol = "tcp";
        out->sourceAddress = makeIpString(packet, ipOffset.value() + 12);
        out->destinationAddress = makeIpString(packet, ipOffset.value() + 16);
        out->sourcePort = src;
        out->destinationPort = dst;
        out->payload = slice(packet, bodyOffset + tcpHeaderLength, bodyLength - tcpHeaderLength);
        return true;
    }

    return false;
}

bool readClassicPcapPackets(std::string_view data, std::vector<PcapPacket>* packets, std::string* error) {
    if (data.size() < 24) {
        if (error)
            *error = "pcap too short";
        return false;
    }

    const auto magic = data.substr(0, 4);
    const bool littleEndian =
        magic == std::string_view("\xd4\xc3\xb2\xa1", 4) || magic == std::string_view("\x4d\x3c\xb2\xa1", 4);
    const bool bigEndian =
        magic == std::string_view("\xa1\xb2\xc3\xd4", 4) || magic == std::string_view("\xa1\xb2\x3c\x4d", 4);
    if (!littleEndian && !bigEndian) {
        if (error)
            *error = "unsupported pcap magic";
        return false;
    }

    std::size_t offset = 24;
    int number = 0;
    while (offset + 16 <= data.size()) {
        const auto capLen = read32(data, offset + 8, littleEndian);
        offset += 16;
        if (capLen > data.size() - offset)
            break;
        const auto packet = data.substr(offset, capLen);
        offset += capLen;
        ++number;

        PcapPacket parsed;
        parsed.number = number;
        if (extractIpPayload(packet, &parsed) && !parsed.payload.empty())
            packets->push_back(std::move(parsed));
    }

    return true;
}

bool readPcapngPackets(std::string_view data, std::vector<PcapPacket>* packets, std::string* error) {
    if (data.size() < 28) {
        if (error)
            *error = "pcapng too short";
        return false;
    }

    bool littleEndian = true;
    bool haveSection = false;
    std::size_t offset = 0;
    int number = 0;
    while (offset + 12 <= data.size()) {
        // The section header gives us byte order. Until then, assume little
        // endian for the block length, which is what Windows pktmon writes.
        const auto blockType = read32(data, offset, littleEndian);
        auto blockLength = read32(data, offset + 4, littleEndian);
        if (blockLength < 12 || blockLength > data.size() - offset) {
            const auto altLength = read32(data, offset + 4, !littleEndian);
            if (altLength < 12 || altLength > data.size() - offset)
                break;
            littleEndian = !littleEndian;
            blockLength = altLength;
        }

        if (blockType == 0x0a0d0d0a) {  // Section Header Block
            if (blockLength >= 16) {
                const auto bomLe = read32(data, offset + 8, true);
                const auto bomBe = read32(data, offset + 8, false);
                if (bomLe == 0x1a2b3c4d) {
                    littleEndian = true;
                    haveSection = true;
                } else if (bomBe == 0x1a2b3c4d) {
                    littleEndian = false;
                    haveSection = true;
                }
            }
        } else if (blockType == 0x00000006 && haveSection) {  // Enhanced Packet Block
            if (blockLength >= 32) {
                const auto capLen = read32(data, offset + 20, littleEndian);
                const std::size_t packetOffset = offset + 28;
                if (capLen <= data.size() - packetOffset && packetOffset + capLen <= offset + blockLength - 4) {
                    ++number;
                    PcapPacket parsed;
                    parsed.number = number;
                    if (extractIpPayload(data.substr(packetOffset, capLen), &parsed) && !parsed.payload.empty())
                        packets->push_back(std::move(parsed));
                }
            }
        }

        offset += blockLength;
    }

    return true;
}

}  // namespace

bool readPcapPackets(const std::string& path, std::vector<PcapPacket>* packets, std::string* error) {
    if (!packets)
        return false;
    packets->clear();

    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        if (error)
            *error = "failed to open " + path;
        return false;
    }
    constexpr std::streamoff kMaxPcapBytes = 256LL * 1024 * 1024;
    const std::streamoff fileSize = file.tellg();
    if (fileSize < 24 || fileSize > kMaxPcapBytes) {
        setFlowProtocolError(error, fileSize < 24 ? "pcap too short" : "pcap exceeds 256 MiB safety limit");
        return false;
    }
    file.seekg(0, std::ios::beg);
    Bytes data(static_cast<std::size_t>(fileSize), '\0');
    if (!file.read(data.data(), fileSize) || file.bad()) {
        setFlowProtocolError(error, "failed to read pcap file");
        return false;
    }

    if (data.compare(0, 4, "\x0a\x0d\x0d\x0a", 4) == 0)
        return readPcapngPackets(data, packets, error);

    std::string classicError;
    if (readClassicPcapPackets(data, packets, &classicError))
        return true;

    if (error)
        *error = "unsupported capture format: " + classicError;
    return false;
}

}  // namespace logi::flow::lib
