#pragma once

#include "logi/flow/lib/MarconiCrypto.hpp"

#include <chrono>
#include <string>
#include <vector>

namespace logi::flow::cli {

using logi::flow::lib::Bytes;
using logi::flow::lib::Frame;

using Args = std::vector<std::string>;
using Clock = std::chrono::steady_clock;

}  // namespace logi::flow::cli
