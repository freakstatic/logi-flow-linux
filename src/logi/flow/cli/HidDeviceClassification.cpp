#include "logi/flow/cli/HidSwitch.hpp"

#include "logi/flow/cli/CliCommon.hpp"

namespace logi::flow::cli {

bool looksLikePointerDevice(const HidRawDeviceInfo& device) {
    if (containsCi(device.hidName, "Receiver"))
        return false;
    if (device.hasRelativeAxes || device.hasAbsoluteAxes)
        return true;
    return containsCi(device.hidName, "Mouse") || containsCi(device.hidName, "Master") ||
           containsCi(device.hidName, "Trackball") || containsCi(device.hidName, "Touchpad");
}

bool looksLikeKeyboardDevice(const HidRawDeviceInfo& device) {
    if (containsCi(device.hidName, "Receiver"))
        return false;
    if (containsCi(device.hidName, "Keyboard") || containsCi(device.hidName, "Keys"))
        return true;
    if (looksLikePointerDevice(device))
        return false;
    return device.hasInputKeys;
}

}  // namespace logi::flow::cli
