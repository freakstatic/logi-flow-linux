#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <iosfwd>
#include <string>
#include <string_view>

namespace logi::flow::cli {

void usage(std::ostream& out);

[[nodiscard]] bool usageForTopic(std::string_view topic, std::ostream& out);

[[nodiscard]] bool rejectRemovedLocalChannel(const Args& args, std::ostream& err);

[[nodiscard]] std::string jsonEscape(std::string_view s);

[[nodiscard]] std::string jq(std::string_view s);

}
