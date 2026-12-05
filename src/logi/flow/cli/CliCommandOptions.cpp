#include "logi/flow/cli/CliCommandOptions.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliOptionParser.hpp"

namespace logi::flow::cli {

bool parseSetupOptions(const Args& args, SetupOptions* options, std::string* error) {
    if (options == nullptr) {
        if (error != nullptr)
            *error = "setup options output is null";
        return false;
    }
    *options = {};
    if (hasArg(args, "--help") || hasArg(args, "-h")) {
        options->help = true;
        if (error != nullptr)
            error->clear();
        return true;
    }

    const auto parsed = parseCliOptions(args,
                                        {{"--mouse", true},
                                         {"--keyboard", true},
                                         {"--channel", true},
                                         {"--dry-run", false},
                                         {"--start", false},
                                         {"--no-link-device", false}},
                                        false, "setup", error);
    if (!parsed)
        return false;

    options->mouseIndex = parsed->value("--mouse");
    options->keyboardIndex = parsed->value("--keyboard");
    options->dryRun = parsed->has("--dry-run");
    options->start = parsed->has("--start");
    options->disableLinkDevice = parsed->has("--no-link-device");

    if (const auto channelValue = parsed->value("--channel")) {
        const auto channel = parseInt(*channelValue);
        if (!channel || *channel < 0 || *channel > 255) {
            if (error != nullptr)
                *error = "invalid --channel; use 0..255 (0-based protocol slot, e.g. 0 = Easy-Switch 1)";
            return false;
        }
        options->channel = static_cast<std::uint32_t>(*channel);
    }

    if (options->dryRun && options->start) {
        if (error != nullptr)
            *error = "--dry-run cannot be combined with --start";
        return false;
    }
    if (options->disableLinkDevice && options->keyboardIndex.has_value()) {
        if (error != nullptr)
            *error = "--keyboard and --no-link-device cannot be combined";
        return false;
    }
    if (error != nullptr)
        error->clear();
    return true;
}

bool parseStatusOptions(const Args& args, StatusOptions* options, std::string* error) {
    if (options == nullptr) {
        if (error != nullptr)
            *error = "status options output is null";
        return false;
    }
    *options = {};
    if (hasArg(args, "--help") || hasArg(args, "-h")) {
        options->help = true;
        if (error != nullptr)
            error->clear();
        return true;
    }

    const auto parsed = parseCliOptions(args,
                                        {{"--host", true},
                                         {"--port", true},
                                         {"--interval-ms", true},
                                         {"--watch", false},
                                         {"--raw", false},
                                         {"--json", false}},
                                        false, "status", error);
    if (!parsed)
        return false;

    if (const auto host = parsed->value("--host"))
        options->host = *host;
    if (const auto port = parsed->value("--port")) {
        const auto value = parseInt(*port);
        if (!value || *value <= 0 || *value > 65535) {
            if (error != nullptr)
                *error = "invalid --host/--port";
            return false;
        }
        options->port = *value;
    }
    options->watch = parsed->has("--watch");
    options->raw = parsed->has("--raw");
    options->json = parsed->has("--json");
    if (options->raw && options->json) {
        if (error != nullptr)
            *error = "--raw and --json cannot be combined";
        return false;
    }
    if (const auto interval = parsed->value("--interval-ms")) {
        const auto value = parseInt(*interval);
        if (!value || *value < 250 || *value > 60000) {
            if (error != nullptr)
                *error = "invalid --interval-ms; use 250..60000";
            return false;
        }
        if (!options->watch) {
            if (error != nullptr)
                *error = "--interval-ms requires --watch";
            return false;
        }
        options->intervalMs = *value;
    }
    if (error != nullptr)
        error->clear();
    return true;
}

std::optional<bool> parseLinkDeviceChoice(const std::string& response, bool defaultEnabled) {
    const std::string choice = lower(trim(response));
    if (choice.empty())
        return defaultEnabled;
    if (choice == "y" || choice == "yes")
        return true;
    if (choice == "n" || choice == "no")
        return false;
    return std::nullopt;
}

}
