#include "logi/flow/cli/FlowCli.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliControl.hpp"
#include "logi/flow/cli/CliDevice.hpp"
#include "logi/flow/cli/CliPeers.hpp"
#include "logi/flow/cli/CliServeConfig.hpp"
#include "logi/flow/cli/CliSetup.hpp"
#include "logi/flow/cli/CliUsage.hpp"
#include "logi/flow/cli/HidSwitch.hpp"
#include "logi/flow/cli/PeerDaemon.hpp"
#include "logi/flow/cli/SocketUtil.hpp"

#include <sys/socket.h>

#include <array>
#include <cerrno>
#include <iostream>
#include <sstream>
#include <string>

namespace logi::flow::cli {

namespace {

bool daemonAlreadyRunning(const std::string& bindAddress, int controlPort) {
    if (controlPort <= 0 || controlPort > 65535)
        return false;

    std::ostringstream ignored;
    const std::string host = (bindAddress.empty() || isAnyAddress(bindAddress)) ? "127.0.0.1" : bindAddress;
    UniqueFd fd(connectTcp(host, static_cast<std::uint16_t>(controlPort), 300, ignored));
    if (!fd)
        return false;
    if (!writeAll(fd.get(), "status\n", 300))
        return false;
    if (!fdReadable(fd.get(), 300))
        return false;

    std::array<char, 256> buf{};
    ssize_t n = 0;
    do {
        n = recv(fd.get(), buf.data(), buf.size(), 0);
    } while (n < 0 && errno == EINTR);
    return n > 0;
}

int commandServePeer(const Args& args, std::ostream& out, std::ostream& err) {
    if (hasArg(args, "--help") || hasArg(args, "-h")) {
        static_cast<void>(usageForTopic("serve-peer", out));
        return 0;
    }

    auto cfgOpt = parseServeConfig(args, out, err);
    if (!cfgOpt)
        return 2;
    ServeConfig cfg = std::move(*cfgOpt);
    if (cfg.controlPort > 0 && daemonAlreadyRunning(cfg.controlBindAddress, cfg.controlPort)) {
        out << "daemon already running\n";
        return 0;
    }
    return runPeerDaemon(std::move(cfg), out, err);
}
}

int runCli(int argc, char** argv) {
    Args args;
    for (int i = 0; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }

    if (args.size() >= 3 && args[1] == "--help") {
        if (!usageForTopic(args[2], std::cout)) {
            std::cerr << "unknown help topic: " << args[2] << "\n";
            usage(std::cerr);
            return 2;
        }
        return 0;
    }
    if (args.size() < 2 || args[1] == "--help" || args[1] == "-h") {
        usage(std::cout);
        return args.size() < 2 ? 2 : 0;
    }

    const std::string command = args[1];
    Args rest(args.begin() + 2, args.end());
    if (command == "help") {
        if (rest.empty()) {
            usage(std::cout);
            return 0;
        }
        if (!usageForTopic(rest.front(), std::cout)) {
            std::cerr << "unknown help topic: " << rest.front() << "\n";
            usage(std::cerr);
            return 2;
        }
        return 0;
    }

    if (command == "setup") {
        bool startDaemon = false;
        const int result = commandSetup(rest, std::cout, std::cerr, &startDaemon);
        if (result != 0)
            return result;
        if (hasArg(rest, "--dry-run"))
            return 0;

        Bytes status;
        const bool daemonAlreadyRunning = queryControlStatus("127.0.0.1", 59900, &status);
        if (daemonAlreadyRunning) {
            std::cout
                << "A daemon is already reachable on 127.0.0.1:59900. Restart it to apply any changed settings.\n";
            return 0;
        }
        if (!startDaemon) {
            std::cout << "To start the daemon later, run: logi-flow-cli daemon\n";
            return 0;
        }
        std::cout << "Starting daemon in the foreground; press Ctrl-C to stop it.\n";
        Args daemonArgs{"--forever", "--control-port", "59900", "--manual-advertise"};
        return commandServePeer(daemonArgs, std::cout, std::cerr);
    }

    if (command == "status")
        return commandStatus(rest, std::cout, std::cerr);

    if (command == "scan") {
        return commandScan(rest, std::cout, std::cerr);
    }

    if (command == "pair") {
        return commandPair(rest, std::cout, std::cerr);
    }

    if (command == "serve-peer") {
        return commandServePeer(rest, std::cout, std::cerr);
    }

    if (command == "daemon") {
        if (hasArg(rest, "--help") || hasArg(rest, "-h")) {
            static_cast<void>(usageForTopic("daemon", std::cout));
            return 0;
        }
        Args daemonArgs = rest;
        if (rejectRemovedLocalChannel(daemonArgs, std::cerr)) {
            return 2;
        }

        if (!hasArg(daemonArgs, "--forever")) {
            daemonArgs.emplace_back("--forever");
        }

        if (argValue(daemonArgs, "--control-port").empty()) {
            daemonArgs.emplace_back("--control-port");
            daemonArgs.emplace_back("59900");
        }
        if (!hasArg(daemonArgs, "--auto-advertise") && !hasArg(daemonArgs, "--manual-advertise")) {
            daemonArgs.emplace_back("--manual-advertise");
        }

        removeAll(&daemonArgs, "--auto-advertise");
        return commandServePeer(daemonArgs, std::cout, std::cerr);
    }

    if (command == "control") {
        return commandControl(rest, std::cout, std::cerr);
    }

    if (command == "clipboard") {
        return commandClipboard(rest, std::cout, std::cerr);
    }

    if (command == "place") {
        return commandPlace(rest, std::cout, std::cerr);
    }

    if (command == "switch") {
        return commandSwitch(rest, std::cout, std::cerr);
    }

    if (command == "enable") {
        return commandToggleEnabled(rest, true, std::cout, std::cerr);
    }

    if (command == "disable") {
        return commandToggleEnabled(rest, false, std::cout, std::cerr);
    }

    if (command == "unpair") {
        return commandUnpair(rest, std::cout, std::cerr);
    }

    if (command == "device") {
        return commandDevice(rest, std::cout, std::cerr);
    }

    if (command == "hid-list") {
        return commandHidList(rest, std::cout, std::cerr);
    }

    if (command == "hid-switch") {
        return commandHidSwitch(rest, std::cout, std::cerr);
    }

    std::cerr << "unknown command: " << command << "\n";
    usage(std::cerr);
    return 2;
}

}
