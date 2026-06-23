
#include "logi/flow/cli/CliUsage.hpp"

#include "logi/flow/cli/CliCommon.hpp"

#include <array>
#include <cctype>
#include <cstdio>

namespace logi::flow::cli {

void usage(std::ostream& out) {
    out << "Usage:\n"
        << "  logi-flow-cli scan [--bind ADDR] [--broadcast ADDR] [--timeout-ms 3000] [--passive] [--json] [--debug]\n"
        << "  logi-flow-cli pair [--peer ADDR] [--control-host ADDR] [--control-port 59900] [--timeout-ms 60000] "
           "[--no-block]\n"
        << "  logi-flow-cli serve-peer [--bind ADDR] [--peer ADDR] [--broadcast ADDR] [--local-hostname NAME] "
           "[--flow-channel N] [--flow-device /dev/hidrawN] [--timeout-ms 120000] [--forever] [--control-port "
           "PORT] [--control-bind ADDR] [--state-file PATH] [--no-reconnect]\n"
        << "  logi-flow-cli daemon [--flow-channel N] [serve-peer options...]  # serve-peer --forever "
           "--control-port 59900\n"
        << "  logi-flow-cli clipboard [TEXT|--hex HEX|--pull] [--host ADDR] [--port 59900] "
           "[--format NAME] [--seq N]\n"
        << "  logi-flow-cli control [--host ADDR] [--port 59900] status|advertise "
           "[--pair|after-remove]|scan|switch|clipboard|unpair|service-enable|service-disable|peer-enable|peer-disable|disable|enable [--debug]\n"
        << "  logi-flow-cli device show|add|remove [--path /dev/hidrawN|--index N|--all]\n"
        << "  logi-flow-cli hid-list [--json] [--timeout-ms 500]\n"
        << "  logi-flow-cli hid-switch [--channel 1..3|--host-index N] [--control-host ADDR] [--control-port 59900] "
           "[--timeout-ms 1000] [--dry-run]\n"
        << "  logi-flow-cli hid-switch --device /dev/hidrawN --device-idx N --feature-idx N [--channel "
           "1..3|--host-index N] [--timeout-ms 150] [--dry-run]\n"
        << "  logi-flow-cli hid-switch --index N [--channel 1..3|--host-index N] [--timeout-ms 1000] [--dry-run]\n";
}

bool rejectRemovedLocalChannel(const Args& args, std::ostream& err) {
    if (!hasArg(args, "--local-channel"))
        return false;
    err << "--local-channel was removed; use --flow-channel for Flow peer identity, or hid-switch --channel for "
           "HID/Easy-Switch slot\n";
    return true;
}

std::string jsonEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\b':
                out += "\\b";
                break;
            case '\f':
                out += "\\f";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (c < 0x20) {
                    std::array<char, 7> buf{};
                    std::snprintf(buf.data(), buf.size(), "\\u%04x", c);
                    out += buf.data();
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

std::string jq(std::string_view s) {
    return "\"" + jsonEscape(s) + "\"";
}

}  // namespace logi::flow::cli
