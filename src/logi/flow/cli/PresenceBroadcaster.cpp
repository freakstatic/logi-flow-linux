
#include "logi/flow/cli/PresenceBroadcaster.hpp"

namespace logi::flow::cli {

void PresenceBroadcaster::broadcast() const {
    if (adState.advertisingActive(daemonStart)) {
        if (!peerAddress.empty())
            udp.sendBroadcastPresenceTo(peerAddress);
        if (!connection.advertisePeerAddress.empty())
            udp.sendBroadcastPresenceTo(connection.advertisePeerAddress);
        udp.sendBroadcastPresenceTo(broadcastAddress);
    }
}

}  // namespace logi::flow::cli
