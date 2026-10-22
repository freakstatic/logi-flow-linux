
#pragma once

#include "logi/flow/cli/CliTypes.hpp"
#include "logi/flow/cli/HidSwitchPolicy.hpp"
#include "logi/flow/cli/SessionReadiness.hpp"

#include <openssl/crypto.h>

#include <cstdint>
#include <optional>
#include <string>

namespace logi::flow::cli {

// Shared state for an outbound Flow session while commandServePeer is waiting
// for an inbound peer. PreSessionControlHandler reads this state so control
// commands can operate on a session initiated by the daemon before Windows
// reconnects inbound.
struct OutboundSessionState {
    struct PendingSwitchRequest {
        std::uint32_t direction = 0;
        float position = 0.55f;
        int count = 1;
        bool adaptiveRetry = false;
        bool suppressOptimisticSwitch = false;
        HidSwitchPolicy hidPolicy;
        std::optional<logi::flow::cli::Clock::time_point> notBefore;
    };

    bool active = false;
    SessionReadiness readiness{SessionReadiness::Mode::OutboundSaved};
    bool lastHandoffCompleted = false;
    bool lastPaired = false;
    bool unpairRequested = false;
    bool pendingInitiateFlow = false;
    HidSwitchPolicy pendingHidPolicy;

    std::string peerHostName;
    bool peerChannelKnown = false;
    std::uint32_t peerChannel = 0;
    std::uint32_t peerKeyboardChannel = lib::unsetSettingsKeyboardChannel();
    std::uint32_t lastSettingsCounter = 0;

    int frames = 0;
    Bytes sessionKeyId;
    Bytes sessionKey;
    int sockFd = -1;
    std::optional<PendingSwitchRequest> pendingSwitchRequest;

    void clear() {
        // Preserve lastHandoffCompleted/lastPaired; callers use those result flags after
        // clearing per-connection handles and key material.
        active = false;
        readiness.reset();
        unpairRequested = false;
        pendingInitiateFlow = false;
        pendingHidPolicy = {};
        peerHostName.clear();
        peerChannelKnown = false;
        peerChannel = 0;
        peerKeyboardChannel = lib::unsetSettingsKeyboardChannel();
        lastSettingsCounter = 0;
        frames = 0;
        // Securely wipe key material before clearing.
        if (!sessionKeyId.empty())
            OPENSSL_cleanse(sessionKeyId.data(), sessionKeyId.size());
        if (!sessionKey.empty())
            OPENSSL_cleanse(sessionKey.data(), sessionKey.size());
        sessionKeyId.clear();
        sessionKey.clear();
        sockFd = -1;
        pendingSwitchRequest.reset();
    }
};

}  // namespace logi::flow::cli
