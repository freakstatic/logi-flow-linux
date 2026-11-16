#include "logi/flow/lib/protocol/ProtocolIdentity.hpp"

bool identityDomain() {
    namespace w = logi::flow::lib;
    const w::ProtocolIdentity identity{w::makeDeviceIdentityFromUniq("01-02-03-04"), {}};
    return identity.device.size() == 8 && identity.keyboard.empty();
}
