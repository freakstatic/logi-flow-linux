
#include "logi/flow/cli/CliUsage.hpp"

#include "logi/flow/cli/CliCommon.hpp"

namespace logi::flow::cli {

void usage(std::ostream& out) {
    out << "Usage:\n"
        << "  logi-flow-cli setup [--mouse INDEX] [--keyboard INDEX|--no-link-device] [--channel N] [--dry-run] "
           "[--start]\n"
        << "  logi-flow-cli status [--host ADDR] [--port 59900] [--watch] [--interval-ms 1000] [--raw]\n"
        << "  logi-flow-cli help [setup|status|daemon|device|pair|clipboard]\n"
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
           "[--add --peer "
           "ADDR]|scan|switch|clipboard|unpair|service-enable|service-disable|peer-enable|peer-disable|disable|enable "
           "[--debug]\n"
        << "    Peer routing: --peer-id ID [--connection N] (see control status); switch also accepts --request-id N\n"
        << "  logi-flow-cli device show|add|remove [--path /dev/hidrawN|--index N|--all]\n"
        << "  logi-flow-cli hid-list [--json] [--timeout-ms 500]\n"
        << "  logi-flow-cli hid-switch [--channel 1..3|--host-index N] [--control-host ADDR] [--control-port 59900] "
           "[--timeout-ms 1000] [--dry-run]\n"
        << "  logi-flow-cli hid-switch --device /dev/hidrawN --device-idx N --feature-idx N [--channel "
           "1..3|--host-index N] [--timeout-ms 150] [--dry-run]\n"
        << "  logi-flow-cli hid-switch --index N [--channel 1..3|--host-index N] [--timeout-ms 1000] [--dry-run]\n";
}

bool usageForTopic(std::string_view topic, std::ostream& out) {
    if (topic == "setup") {
        out << "Usage:\n"
            << "  logi-flow-cli setup [--mouse INDEX] [--keyboard INDEX|--no-link-device] [--channel N] [--dry-run] "
               "[--start]\n\n"
            << "Choose a mouse first. Interactively, setup then asks whether to enable a keyboard link device; if "
               "yes,\n"
            << "it lists Logitech keyboards. Mouse and keyboard indexes each start at 0 in their own lists.\n"
            << "--keyboard INDEX enables linking non-interactively; --no-link-device disables it. Saved settings "
               "prefer the\n"
            << "device serial/uniq identifier and can follow a device when its /dev/hidrawN path changes.\n"
            << "Without --start, setup only saves settings. --start runs the daemon in the foreground.\n"
            << "Run interactively to get selection prompts, or use --mouse/--keyboard for scripts.\n";
        return true;
    }
    if (topic == "status") {
        out << "Usage:\n"
            << "  logi-flow-cli status [--host ADDR] [--port 59900] [--watch] [--interval-ms 1000] [--raw]\n\n"
            << "Shows daemon, Flow peer, channel, and clipboard state. --watch polls repeatedly; --raw prints the\n"
            << "underlying key=value control response.\n";
        return true;
    }
    if (topic == "daemon") {
        out << "Usage:\n"
            << "  logi-flow-cli daemon [--flow-channel N] [serve-peer options...]\n\n"
            << "Uses saved device settings when available, resolves saved devices by serial/uniq, and infers the\n"
            << "Flow channel from the configured mouse. Run `logi-flow-cli setup` to configure devices first.\n"
            << "Attempts saved-peer reconnect on startup unless --no-reconnect or a removal guard is active.\n"
            << "Default manual advertising controls fresh pairing, not saved-peer reconnect.\n";
        return true;
    }
    if (topic == "device") {
        out << "Usage:\n"
            << "  logi-flow-cli device show\n"
            << "  logi-flow-cli device add (--path /dev/hidrawN|--index N) [--kind mouse|keyboard]\n"
            << "  logi-flow-cli device remove [--path /dev/hidrawN|--index N|--all]\n\n"
            << "Indexes refer to the current `enumerateHidrawDevices()` ordering. Prefer `setup` for guided "
               "configuration.\n";
        return true;
    }
    if (topic == "pair") {
        out << "Usage:\n"
            << "  logi-flow-cli pair [--peer ADDR] [--control-host ADDR] [--control-port 59900] [--timeout-ms 60000] "
               "[--no-block]\n\n"
            << "Requires a running multi-peer daemon. Adds a computer without replacing a saved pairing.\n";
        return true;
    }
    if (topic == "clipboard") {
        out << "Usage:\n"
            << "  logi-flow-cli clipboard TEXT\n"
            << "  logi-flow-cli clipboard --hex HEX [--format NAME] [--seq N]\n"
            << "  logi-flow-cli clipboard [--pull] [--peer-id ID --connection N]\n\n"
            << "Pipe text to send it from stdin. --pull fetches pending remote data in bounded chunks; file\n"
            << "transfers are limited to 64 MiB total and directories are unsupported.\n";
        return true;
    }
    return false;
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
                    constexpr std::string_view digits = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(digits[c >> 4]);
                    out.push_back(digits[c & 0x0f]);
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
