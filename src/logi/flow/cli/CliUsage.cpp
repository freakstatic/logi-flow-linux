#include "logi/flow/cli/CliUsage.hpp"

#include "logi/flow/cli/CliCommon.hpp"

namespace logi::flow::cli {

void usage(std::ostream& out) {
    out << "Logi Flow CLI — Logitech Options+ Flow peer for Linux\n\n"
        << "Getting started:\n"
        << "  logi-flow-cli setup [--mouse N] [--keyboard N|--no-link-device] [--channel 0..255] [--dry-run] "
           "[--start]\n"
        << "  logi-flow-cli daemon [--flow-channel 0..255] [serve-peer options...]\n"
        << "  logi-flow-cli status [--watch] [--interval-ms 1000] [--json|--raw]\n\n"
        << "Daily control (PEER accepts hostname, IP, Easy-Switch channel, or id prefix):\n"
        << "  logi-flow-cli switch [PEER] [left|right] [--pos 0.55] [--no-hid]\n"
        << "  logi-flow-cli place [PEER] left|right\n"
        << "  logi-flow-cli enable [PEER]\n"
        << "  logi-flow-cli disable [PEER]\n"
        << "  logi-flow-cli clipboard [TEXT|--hex HEX|--pull] [--peer PEER] [--format NAME]\n\n"
        << "Pairing & devices:\n"
        << "  logi-flow-cli scan [--timeout-ms 3000] [--passive] [--json] [--debug]\n"
        << "  logi-flow-cli pair [--peer ADDR] [--host ADDR] [--port 59900] [--timeout-ms 60000] [--no-block]\n"
        << "  logi-flow-cli unpair [PEER]\n"
        << "  logi-flow-cli device show [--raw] | add | remove [--path /dev/hidrawN|--index N|--all]\n"
        << "  logi-flow-cli hid-list [--json] [--timeout-ms 500]\n"
        << "  logi-flow-cli hid-switch [--channel 1..3|--host-index 0..255] [--index N] [--dry-run]\n\n"
        << "Advanced:\n"
        << "  logi-flow-cli serve-peer [--bind ADDR] [--peer ADDR] [--broadcast ADDR] [--local-hostname NAME]\n"
        << "                           [--flow-channel 0..255] [--flow-device /dev/hidrawN] [--timeout-ms 120000]\n"
        << "                           [--forever] [--control-port PORT] [--control-bind ADDR]\n"
        << "                           [--state-file PATH] [--no-reconnect]\n"
        << "  logi-flow-cli control [--host ADDR] [--port 59900] [--peer PEER|--peer-id ID --connection N]\n"
        << "                        status|advertise|scan|switch|peer-place|clipboard|unpair|\n"
        << "                        service-enable|service-disable|peer-enable|peer-disable|enable|disable\n\n"
        << "Channel numbering:\n"
        << "  setup --channel and daemon --flow-channel use 0-based Flow protocol slots (0 = Easy-Switch 1).\n"
        << "  hid-switch --channel uses 1-based Easy-Switch buttons (1..3); --host-index uses 0-based slots.\n\n"
        << "Run `logi-flow-cli help <command>` for details on:\n"
        << "  setup, status, daemon, serve-peer, switch, place, enable, disable, pair, unpair,\n"
        << "  scan, clipboard, device, hid-list, hid-switch, control\n";
}

bool usageForTopic(std::string_view topic, std::ostream& out) {
    if (topic == "setup") {
        out << "Usage:\n"
            << "  logi-flow-cli setup [--mouse INDEX] [--keyboard INDEX|--no-link-device] [--channel 0..255]\n"
            << "                      [--dry-run] [--start]\n\n"
            << "Guided setup for your Logitech Flow mouse and optional linked keyboard. Saved settings track\n"
            << "devices by serial/uniq so they follow /dev/hidrawN changes across reboots. --channel takes a\n"
            << "0-based Flow protocol slot (0 = Easy-Switch 1, 1 = Easy-Switch 2, 2 = Easy-Switch 3). Pass\n"
            << "--start to run the daemon in the foreground right after saving.\n";
        return true;
    }
    if (topic == "status") {
        out << "Usage:\n"
            << "  logi-flow-cli status [--host ADDR] [--port 59900] [--watch] [--interval-ms 1000] [--json|--raw]\n\n"
            << "Shows Flow state, local Easy-Switch channel (1-based) and protocol slot (0-based), mouse\n"
            << "ownership, and each peer's connection state and horizontal side. --watch refreshes continuously;\n"
            << "--json outputs structured JSON; --raw prints the underlying key=value control response.\n";
        return true;
    }
    if (topic == "daemon") {
        out << "Usage:\n"
            << "  logi-flow-cli daemon [--flow-channel 0..255] [serve-peer options...]\n\n"
            << "Runs the persistent Flow daemon on control port 59900 using saved device settings from `setup`.\n"
            << "--flow-channel takes a 0-based Flow protocol slot (0 = Easy-Switch 1). Automatically reconnects\n"
            << "to saved peers on startup unless --no-reconnect is passed.\n";
        return true;
    }
    if (topic == "serve-peer") {
        out << "Usage:\n"
            << "  logi-flow-cli serve-peer [--bind ADDR] [--peer ADDR] [--broadcast ADDR] [--local-hostname NAME]\n"
            << "                           [--flow-channel 0..255] [--flow-device /dev/hidrawN] [--timeout-ms 120000]\n"
            << "                           [--forever] [--control-port PORT] [--control-bind ADDR]\n"
            << "                           [--state-file PATH] [--manual-advertise] [--no-reconnect]\n\n"
            << "Low-level peer daemon entry point. --flow-channel takes a 0-based Flow protocol slot\n"
            << "(0 = Easy-Switch 1). Prefer `logi-flow-cli daemon` for normal persistent use.\n";
        return true;
    }
    if (topic == "place") {
        out << "Usage:\n"
            << "  logi-flow-cli place [PEER] left|right [--host ADDR] [--port 59900]\n\n"
            << "Sets a peer's horizontal position relative to this computer and syncs the updated layout to\n"
            << "connected Windows Flow peers. PEER can be a hostname, IP, Easy-Switch channel, or id prefix,\n"
            << "and may be omitted when only one ready peer is available.\n";
        return true;
    }
    if (topic == "switch") {
        out << "Usage:\n"
            << "  logi-flow-cli switch [PEER] [left|right] [--pos 0..1] [--no-hid] [--hid-dry-run]\n"
            << "                       [--host ADDR] [--port 59900]\n\n"
            << "Requests a Flow host switch to PEER. When direction is omitted, uses the peer's known\n"
            << "horizontal side. PEER can be a hostname, IP, Easy-Switch channel, or id prefix.\n";
        return true;
    }
    if (topic == "enable" || topic == "disable") {
        out << "Usage:\n"
            << "  logi-flow-cli " << topic << " [PEER] [--host ADDR] [--port 59900]\n\n"
            << "Without PEER, " << (topic == "enable" ? "enables" : "pauses")
            << " Flow globally. With PEER (hostname, IP, channel, or id prefix),\n"
            << (topic == "enable" ? "enables" : "disables") << " switching for that specific peer.\n";
        return true;
    }
    if (topic == "device") {
        out << "Usage:\n"
            << "  logi-flow-cli device show [--raw]\n"
            << "  logi-flow-cli device add (--path /dev/hidrawN|--index N) [--kind mouse|keyboard]\n"
            << "  logi-flow-cli device remove [--path /dev/hidrawN|--index N|--kind mouse|keyboard|--all]\n\n"
            << "Inspect or update saved mouse/keyboard devices. Indexes match `logi-flow-cli hid-list`.\n"
            << "Prefer `logi-flow-cli setup` for guided configuration.\n";
        return true;
    }
    if (topic == "scan") {
        out << "Usage:\n"
            << "  logi-flow-cli scan [--timeout-ms 3000] [--bind ADDR] [--broadcast ADDR]\n"
            << "                     [--passive] [--json] [--debug]\n\n"
            << "Scans the local network for Logitech Options+ Flow peers over UDP 59870/59871.\n"
            << "Pass --passive to listen without sending active discovery probes.\n";
        return true;
    }
    if (topic == "pair") {
        out << "Usage:\n"
            << "  logi-flow-cli pair [--peer ADDR] [--host ADDR] [--port 59900]\n"
            << "                     [--timeout-ms 60000] [--no-block]\n\n"
            << "Pairs an additional computer through the running daemon without replacing existing pairings.\n"
            << "--control-host and --control-port are accepted as aliases for --host and --port.\n";
        return true;
    }
    if (topic == "unpair") {
        out << "Usage:\n"
            << "  logi-flow-cli unpair [PEER] [--host ADDR] [--port 59900]\n\n"
            << "Removes PEER (hostname, IP, Easy-Switch channel, or id prefix) from Flow.\n";
        return true;
    }
    if (topic == "clipboard") {
        out << "Usage:\n"
            << "  logi-flow-cli clipboard TEXT [--peer PEER] [--host ADDR] [--port 59900]\n"
            << "  logi-flow-cli clipboard --hex HEX [--peer PEER] [--format NAME] [--seq N]\n"
            << "  logi-flow-cli clipboard --pull [--peer PEER]\n\n"
            << "Pipe text to send it from stdin. --pull fetches pending remote clipboard data in bounded chunks\n"
            << "(file transfers are limited to 64 MiB total; directories are unsupported).\n";
        return true;
    }
    if (topic == "hid-list") {
        out << "Usage:\n"
            << "  logi-flow-cli hid-list [--json] [--timeout-ms 500]\n\n"
            << "Lists local hidraw devices and probes Logitech HID++ ChangeHost (0x1814) targets.\n";
        return true;
    }
    if (topic == "hid-switch") {
        out << "Usage:\n"
            << "  logi-flow-cli hid-switch [--channel 1..3|--host-index 0..255] [--index N|--path /dev/hidrawN]\n"
            << "                           [--timeout-ms 1000] [--dry-run] [--control-host ADDR] [--port 59900]\n\n"
            << "Switches a Logitech HID++ device to an Easy-Switch slot. --channel takes a 1-based Easy-Switch\n"
            << "button (1..3); --host-index (or --host) takes a raw 0-based HID++ host index (0..255).\n"
            << "If omitted, infers the peer channel from the running daemon.\n";
        return true;
    }
    if (topic == "control") {
        out << "Usage:\n"
            << "  logi-flow-cli control [--host ADDR] [--port 59900] [--peer PEER|--peer-id ID --connection N]\n"
            << "                        status|advertise [stop|--stop|--ms N|--seconds N|--peer "
               "ADDR|--pair|--add|--no-block]|\n"
            << "                        scan|switch|peer-place|clipboard|unpair|\n"
            << "                        service-enable|service-disable|peer-enable|peer-disable|enable|disable\n\n"
            << "Sends low-level control commands to the running daemon over local TCP.\n";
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
                    constexpr std::string_view digits{"0123456789abcdef"};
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

}
