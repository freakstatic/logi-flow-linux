#include "logi/flow/lib/FlowProtocol.hpp"
#include "logi/flow/lib/PlaintextPacket.hpp"
#include "logi/flow/lib/ProtocolContext.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>

namespace {
bool guardAllocation = false;
bool oversizedAllocation = false;
}

void* operator new(std::size_t size) {
    if (guardAllocation && size > 1024 * 1024) {
        oversizedAllocation = true;
        throw std::bad_alloc();
    }
    if (auto* result = std::malloc(size ? size : 1))
        return result;
    throw std::bad_alloc();
}
void operator delete(void* pointer) noexcept {
    std::free(pointer);
}
void operator delete(void* pointer, std::size_t) noexcept {
    std::free(pointer);
}

namespace {
namespace flow = logi::flow::lib;
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

void testBoundedPeerStrings() {
    const auto hugeLength = flow::encodeSizeT(512 * 1024 * 1024);
    const auto malicious = std::string("FARS") + hugeLength + std::string("\0\1\1", 3);
    guardAllocation = true;
    const auto fars = flow::parseFarsPacketResult(malicious);
    guardAllocation = false;
    require(!fars && !oversizedAllocation, "tiny FARS allocated the declared class length");
    const auto identity = flow::hexToBytes("0012345601020304");
    const auto codec = flow::ProtocolContext::create({identity, {}}).value();
    const auto connect = identity + std::string(4, '\0') + hugeLength;
    guardAllocation = true;
    const auto peer = codec.deviceConnect(connect);
    guardAllocation = false;
    require(!peer && !oversizedAllocation, "tiny DeviceConnect allocated the declared hostname length");
}

void testFrameBoundaries() {
    const auto wire = flow::makeHeartbeatFrame(1, 2, std::string(32, 'I'), std::string(32, 'K'));
    require(!wire.empty(), "synthetic heartbeat build failed");
    std::string frame;
    for (std::size_t length = 0; length < wire.size(); ++length) {
        auto partial = wire.substr(0, length);
        require(flow::readOneFrame(&partial, &frame) == flow::FrameReadStatus::Incomplete,
                "valid partial frame rejected or dispatched");
    }
    auto coalesced = wire + wire;
    for (int i = 0; i < 2; ++i)
        require(flow::readOneFrame(&coalesced, &frame) == flow::FrameReadStatus::Complete && frame == wire,
                "coalesced frames did not preserve their exact bytes");
    require(coalesced.empty(), "frame bytes were not consumed");
    for (const auto size :
         {0u, 1u, 36u, 0x7fffffffu, 0xffffffffu, static_cast<unsigned>(flow::kMaxMarconiFrameBytes)}) {
        std::string input(36, '\0');
        for (unsigned byte = 0; byte < 4; ++byte)
            input[32 + byte] = static_cast<char>(size >> (24 - byte * 8));
        require(flow::readOneFrame(&input, &frame) == flow::FrameReadStatus::Invalid,
                "invalid/oversized frame length was treated as incomplete");
    }
    auto badCipherHeader = wire.substr(0, 44);
    badCipherHeader[37] = 0;
    require(flow::readOneFrame(&badCipherHeader, &frame) == flow::FrameReadStatus::Invalid,
            "invalid cipher header waited for the entire frame");
}

void testExtremeReadOffsets() {
    const flow::Bytes bytes("\x01\x02\x03\x04", 4);
    require(flow::readU32BeAt(bytes, 0) == 0x01020304U, "valid network integer changed");
    for (const int offset : {-1, 1, 4, std::numeric_limits<int>::max() - 1, std::numeric_limits<int>::max()}) {
        require(flow::readU32BeAt(bytes, offset) == 0, "out-of-bounds integer read was accepted");
    }
    for (const int offset : {-1, 4, std::numeric_limits<int>::max() - 1, std::numeric_limits<int>::max()}) {
        int width = 123;
        require(flow::readEncodedSizeT(bytes, offset, &width) == 0 && width == 0,
                "invalid SizeT offset was accepted or retained a length");
    }
    require(flow::makeInitiateFlowBody(0, std::numeric_limits<float>::quiet_NaN()).empty() &&
                flow::makeInitiateFlowBody(0, std::numeric_limits<float>::infinity()).empty(),
            "non-finite outgoing position accepted");
}

void testHostnameSizeBoundaries() {
    const auto id = flow::hexToBytes(flow::kBootstrapKeyIdHex);
    const auto key = flow::hexToBytes(flow::kBootstrapKeyHex);
    for (const auto length : {126, 127, 128, 16381, 16382, 16383, 16384}) {
        const std::string host(length, 'h');
        const auto wire = flow::makePromoteConnectionFrame(host, id, key);
        flow::Frame frame;
        std::string plain;
        require(flow::parseMarconiFrame(wire, &frame) && flow::decryptAesGcm(frame, key, &plain),
                "hostname boundary frame failed");
        const auto packet = flow::parsePlaintextFarsPacket(plain);
        require(packet.parsed() && packet.payload() == flow::encodeSizeT(host.size()) + host,
                "hostname rewrite encoded a wrong payload length");
    }
}

void testConfiguredKeyboardIdentity() {
    const auto identity = flow::hexToBytes("0012345601020304");
    const flow::SettingsPacket settings{.localHostName = "linux",
                                        .localChannel = 0,
                                        .localKeyboardChannel = 0,
                                        .peerHostName = "windows",
                                        .peerChannel = 1,
                                        .peerKeyboardChannel = 2,
                                        .counter = 1,
                                        .peerEnabled = true,
                                        .localEnabled = true};
    auto codec = flow::ProtocolContext::create({flow::defaultDeviceIdentity(), identity}).value();
    auto packet = flow::parseFarsPacketResult(codec.settingsBody(settings).value());
    require(packet && codec.settings(packet.value().payload).value().keyboardIdentity == identity,
            "Settings retained a captured keyboard identity");
    require(!codec.settings(packet.value().payload.substr(0, 40)),
            "truncated Settings supplied a trusted keyboard identity");
    require(codec.setKeyboardIdentity({}).value(), "clearing keyboard identity failed");
    packet = flow::parseFarsPacketResult(codec.settingsBody(settings).value());
    require(packet && !codec.settings(packet.value().payload).value().keyboardIdentity,
            "unknown keyboard identity guessed captured metadata");
    int width = 0;
    const auto layoutLength = flow::readEncodedSizeT(packet.value().payload, 16, &width);
    require(packet.value().payload[16 + width + layoutLength + 5] == 0, "unknown keyboard identity enabled linking");
}
}

int main() {
    try {
        testBoundedPeerStrings();
        testFrameBoundaries();
        testExtremeReadOffsets();
        testHostnameSizeBoundaries();
        testConfiguredKeyboardIdentity();
    } catch (const std::exception& error) {
        std::cerr << "protocol safety regression: " << error.what() << '\n';
        return 1;
    }
}
