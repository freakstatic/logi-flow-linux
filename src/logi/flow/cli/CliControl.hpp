#pragma once

#include "logi/flow/cli/CliTypes.hpp"

#include <iosfwd>
#include <string>

namespace logi::flow::cli {

[[nodiscard]] bool queryControlStatus(const std::string& host, int port, Bytes* reply);

int waitForAdvertiseCompletion(const std::string& host, int port, int timeoutMs, std::ostream& out,
                               const std::string& peerId = {}, bool additive = false);

int commandControl(const Args& args, std::ostream& out, std::ostream& err);

int commandStatus(const Args& args, std::ostream& out, std::ostream& err);

int commandPair(const Args& args, std::ostream& out, std::ostream& err);

int commandClipboard(const Args& args, std::ostream& out, std::ostream& err);

int commandPlace(const Args& args, std::ostream& out, std::ostream& err);

int commandSwitch(const Args& args, std::ostream& out, std::ostream& err);

int commandToggleEnabled(const Args& args, bool enable, std::ostream& out, std::ostream& err);

int commandUnpair(const Args& args, std::ostream& out, std::ostream& err);

}
