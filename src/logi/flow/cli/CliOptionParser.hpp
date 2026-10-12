#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace logi::flow::cli {

struct CliOptionDefinition {
    std::string name;
    bool takesValue = false;
};

struct ParsedCliOptions {
    std::map<std::string, std::string> values;
    std::set<std::string> flags;
    std::vector<std::string> positionals;

    [[nodiscard]] bool has(std::string_view name) const;
    [[nodiscard]] std::optional<std::string> value(std::string_view name) const;
};

/// Parse a command's options, rejecting unknown and repeated options. Values may
/// be supplied as either `--name value` or `--name=value`.
[[nodiscard]] std::optional<ParsedCliOptions> parseCliOptions(const Args& args,
                                                              const std::vector<CliOptionDefinition>& definitions,
                                                              bool allowPositionals, std::string_view commandName,
                                                              std::string* error);

}  // namespace logi::flow::cli
