#include "logi/flow/cli/CliOptionParser.hpp"

#include "logi/flow/cli/CliCommon.hpp"

#include <algorithm>
#include <utility>

namespace logi::flow::cli {

bool ParsedCliOptions::has(std::string_view name) const {
    return flags.find(std::string(name)) != flags.end();
}

std::optional<std::string> ParsedCliOptions::value(std::string_view name) const {
    const auto it = values.find(std::string(name));
    if (it == values.end())
        return std::nullopt;
    return it->second;
}

std::optional<ParsedCliOptions> parseCliOptions(const Args& args,
                                                const std::vector<CliOptionDefinition>& definitions,
                                                bool allowPositionals, std::string_view commandName,
                                                std::string* error) {
    const auto fail = [error](std::string message) -> std::optional<ParsedCliOptions> {
        if (error != nullptr)
            *error = std::move(message);
        return std::nullopt;
    };

    ParsedCliOptions parsed;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& token = args[i];
        if (!startsWith(token, "-")) {
            if (!allowPositionals)
                return fail("unexpected " + std::string(commandName) + " argument: " + token);
            parsed.positionals.push_back(token);
            continue;
        }

        const auto equals = token.find('=');
        const std::string name = token.substr(0, equals);
        const auto definition = std::find_if(definitions.begin(), definitions.end(), [&](const auto& item) {
            return item.name == name;
        });
        if (definition == definitions.end())
            return fail("unexpected " + std::string(commandName) + " argument: " + token);

        const bool hasInlineValue = equals != std::string::npos;
        if (definition->takesValue) {
            if (parsed.values.find(name) != parsed.values.end())
                return fail("duplicate option: " + name);

            std::string value;
            if (hasInlineValue) {
                value = token.substr(equals + 1);
            } else {
                if (i + 1 >= args.size() || startsWith(args[i + 1], "--"))
                    return fail("missing value for " + name);
                value = args[++i];
            }
            if (value.empty())
                return fail("missing value for " + name);
            parsed.values.emplace(name, std::move(value));
        } else {
            if (hasInlineValue)
                return fail("option does not take a value: " + name);
            if (!parsed.flags.insert(name).second)
                return fail("duplicate option: " + name);
        }
    }

    if (error != nullptr)
        error->clear();
    return parsed;
}

}  // namespace logi::flow::cli
