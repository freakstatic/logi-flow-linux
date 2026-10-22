
#include "logi/flow/cli/CliSettings.hpp"

#include "logi/flow/lib/FlowProtocol.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

namespace logi::flow::cli {

using logi::flow::lib::makeSettingsDeviceDataFrame;
using logi::flow::lib::makeRemoveFromFlowSettingsDeviceDataFrame;

Bytes sendPeerSettingsControlFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                   const std::string& localHostName, std::uint32_t localChannel,
                                   std::uint32_t localKeyboardChannel, const std::string& peerHostName,
                                   std::uint32_t peerChannel, std::uint32_t peerKeyboardChannel,
                                   std::uint32_t settingsCounter, bool peerEnabled, bool localEnabled,
                                   const Bytes& bootstrapKeyId, const Bytes& bootstrapKey, const Bytes& keyboardLinkTail,
                                   std::string* message) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty())
        return Bytes("error no active Flow session\n");

    std::string error;
    const Bytes frame = makeSettingsDeviceDataFrame(
        localHostName, localChannel, localKeyboardChannel, peerHostName, peerChannel, peerKeyboardChannel,
        settingsCounter, peerEnabled, localEnabled, bootstrapKeyId, bootstrapKey, keyboardLinkTail, sessionKeyId,
        sessionKey, &error);
    if (frame.empty())
        return Bytes("error SettingsPacket build/encrypt failed: " + error + "\n");
    if (!writeAll(sock, frame))
        return Bytes("error SettingsPacket write failed\n");

    if (message)
        *message = std::string("sent SettingsPacket(peerEnabled=") + (peerEnabled ? "true" : "false") +
                   ") x1 counter=" + std::to_string(settingsCounter);
    return Bytes(std::string("ok ") + (peerEnabled ? "enabled" : "disabled") + " peer=" + peerHostName +
                 " counter=" + std::to_string(settingsCounter) + "\n");
}

bool sendPeerRemoveFromFlowControlFrame(int sock, const Bytes& sessionKeyId, const Bytes& sessionKey,
                                        std::uint32_t localChannel, std::uint32_t peerChannel,
                                        std::uint32_t settingsCounter, const Bytes& bootstrapKeyId,
                                        const Bytes& bootstrapKey, const Bytes& keyboardLinkTail,
                                        std::string* message) {
    if (sock < 0 || sessionKeyId.empty() || sessionKey.empty()) {
        if (message)
            *message = "no active Flow session";
        return false;
    }

    std::string error;
    const Bytes settingsFrame = makeRemoveFromFlowSettingsDeviceDataFrame(
        localChannel, peerChannel, settingsCounter, bootstrapKeyId, bootstrapKey, keyboardLinkTail, sessionKeyId,
        sessionKey, &error);
    if (settingsFrame.empty() || !writeAll(sock, settingsFrame)) {
        if (message)
            *message = "remove-from-flow Settings build/write failed: " + error;
        return false;
    }

    if (message)
        *message = "sent SettingsPacket(--remove-from-flow) counter=" + std::to_string(settingsCounter);
    return true;
}

}  // namespace logi::flow::cli
