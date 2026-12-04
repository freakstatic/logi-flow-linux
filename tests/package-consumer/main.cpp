#include "logi/flow/lib/ClipboardInflate.hpp"
#include "logi/flow/lib/FlowProtocol.hpp"
#include "logi/flow/lib/GlobalDataReassembler.hpp"
#include "logi/flow/lib/PlaintextPacket.hpp"
#include "logi/flow/lib/ProtocolContext.hpp"

#include <openssl/evp.h>

#include <atomic>
#include <iostream>
#include <thread>
#include <vector>

#if defined(THEKOGANS_UTIL_HAVE_XLIB) || defined(THEKOGANS_UTIL_TYPE_Static)
#error "implementation definitions leaked into the consumer compile interface"
#endif

bool hostCryptoWorks() {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    return EVP_Digest("host", 4, digest, &length, EVP_sha256(), nullptr) == 1 && length == 32;
}

bool roundTrip(char identity) {
    namespace flow = logi::flow::lib;
    const flow::Bytes keyId(32, identity);
    const flow::Bytes key(32, 'K');
    const auto codec = flow::ProtocolContext::create({flow::Bytes(8, identity), {}});
    if (!codec)
        return false;
    const auto bytes = codec.value().discoveryFrame(flow::DiscoveryKind::Initiate, {}, 2, keyId, key);
    if (!bytes)
        return false;
    const auto observation = flow::parseDiscoveryDatagram(bytes.value(), keyId, key);
    const auto compressed = flow::deflateClipboardPayload("clipboard");
    flow::GlobalDataReassembler reassembler;
    const auto globalBody = flow::makeGlobalDataBody("sender", flow::makeSetOwnerBody("sender"));
    const auto global = flow::parseFarsPacketResult(globalBody);
    if (!global)
        return false;
    const auto assembled = reassembler.accept(global.value().payload);
    return observation && observation->keyId == keyId && observation->flowChannel == 2 &&
           observation->packetClass == "InitiateDiscoveryPacket" &&
           flow::inflateClipboardPayload(compressed) == "clipboard" && assembled && assembled.value() &&
           assembled.value()->inner.klass == "SetOwnerPacket";
}

int main() {
    if (!hostCryptoWorks())
        return 1;

    std::atomic<bool> go = false;
    std::atomic<bool> ok = true;
    std::vector<std::thread> workers;
    for (char identity : {'A', 'B', 'C', 'D'}) {
        workers.emplace_back([&, identity] {
            while (!go.load())
                std::this_thread::yield();
            if (!roundTrip(identity))
                ok = false;
        });
    }
    go = true;
    for (auto& worker : workers)
        worker.join();
    if (!ok || !hostCryptoWorks()) {
        std::cerr << "installed protocol/OpenSSL coexistence round trip failed\n";
        return 1;
    }
    return 0;
}
