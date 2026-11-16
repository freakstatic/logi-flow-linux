#include "logi/flow/cli/ControlClipboardPull.hpp"

#include "logi/flow/cli/CliCommon.hpp"
#include "logi/flow/cli/CliControlProtocol.hpp"

#include <algorithm>
#include <sstream>
#include <utility>
#include <vector>

namespace logi::flow::cli {

int commandClipboardPull(const Bytes& initialReply, const ClipboardControlRequest& exchange,
                         std::ostream& out, std::ostream& err) {
    const auto metadata = parseControlFields(initialReply);
    if (!startsWith(initialReply, "ok")) {
        out << initialReply;
        return 1;
    }
    if (!metadata.contains("pending") || metadata.at("pending") != "1") {
        out << initialReply;
        return 0;
    }
    const std::string clipboardId = metadata.contains("clipboardId") ? metadata.at("clipboardId") : std::string{};
    const std::string type = metadata.contains("type") ? metadata.at("type") : std::string{};
    if (clipboardId.empty()) {
        err << "clipboard pull response omitted clipboardId\n";
        return 1;
    }
    auto requestChunk = [&](const std::string& request, const std::string& expectedType, std::uint64_t offset,
                            std::uint64_t totalSize, Bytes* chunk) {
        Bytes response;
        if (!exchange(request, &response))
            return false;
        std::string parseError;
        if (!parseClipboardChunk(response, expectedType, clipboardId, offset, totalSize, chunk, &parseError)) {
            err << parseError << "\n";
            return false;
        }
        return true;
    };
    std::ostringstream result;
    if (type == "text") {
        std::uint64_t totalSize = 0;
        if (!parseControlSize(metadata, "totalSize", kMaxClipboardTransferBytes, &totalSize)) {
            err << "invalid clipboard text size\n";
            return 1;
        }
        Bytes data;
        data.reserve(static_cast<std::size_t>(totalSize));
        for (std::uint64_t offset = 0; offset < totalSize;) {
            const auto length = std::min<std::uint64_t>(kClipboardChunkBytes, totalSize - offset);
            Bytes chunk;
            const std::string request = "clipboard pull text-offset=" + std::to_string(offset) +
                                        " length=" + std::to_string(length) + "\n";
            if (!requestChunk(request, "text-chunk", offset, totalSize, &chunk))
                return 1;
            data += chunk;
            offset += chunk.size();
        }
        result << "ok clipboard pending=1 type=text clipboardId=" << clipboardId << " format="
               << (metadata.contains("format") ? metadata.at("format") : std::string{}) << " hex=" << bytesToHex(data)
               << "\n";
    } else if (type == "file") {
        if (!metadata.contains("ready") || metadata.at("ready") != "1") {
            out << initialReply;
            return 0;
        }
        std::uint64_t count = 0;
        if (!parseControlSize(metadata, "clipboardFileCount", 128, &count)) {
            err << "invalid clipboard file count\n";
            return 1;
        }
        struct PulledFile {
            std::string nameHex;
            std::string dataHex;
            std::uint64_t size = 0;
        };
        std::vector<PulledFile> files;
        files.reserve(static_cast<std::size_t>(count));
        std::uint64_t totalBytes = 0;
        for (std::size_t i = 0; i < static_cast<std::size_t>(count); ++i) {
            const std::string prefix = "clipboardFile" + std::to_string(i);
            if (!metadata.contains(prefix + "NameHex")) {
                err << "clipboard file metadata omitted a filename\n";
                return 1;
            }
            PulledFile file;
            file.nameHex = metadata.at(prefix + "NameHex");
            Bytes decodedName;
            if (!decodeControlHex(file.nameHex, &decodedName)) {
                err << "invalid clipboard filename encoding\n";
                return 1;
            }
            if (!parseControlSize(metadata, prefix + "Size", kMaxClipboardTransferBytes, &file.size) ||
                file.size > kMaxClipboardTransferBytes - totalBytes) {
                err << "clipboard file set exceeds size limit\n";
                return 1;
            }
            totalBytes += file.size;
            Bytes data;
            data.reserve(static_cast<std::size_t>(file.size));
            for (std::uint64_t offset = 0; offset < file.size;) {
                const auto length = std::min<std::uint64_t>(kClipboardChunkBytes, file.size - offset);
                Bytes chunk;
                const std::string request = "clipboard pull file-index=" + std::to_string(i) +
                                            " offset=" + std::to_string(offset) +
                                            " length=" + std::to_string(length) + "\n";
                if (!requestChunk(request, "file-chunk", offset, file.size, &chunk))
                    return 1;
                data += chunk;
                offset += chunk.size();
            }
            file.dataHex = bytesToHex(data);
            files.push_back(std::move(file));
        }
        result << "ok clipboard pending=1 type=file clipboardId=" << clipboardId << " clipboardFileCount=" << files.size();
        for (std::size_t i = 0; i < files.size(); ++i)
            result << " clipboardFile" << i << "NameHex=" << files[i].nameHex << " clipboardFile" << i
                   << "Hex=" << files[i].dataHex;
        result << "\n";
    } else {
        err << "unsupported clipboard pull response type: " << type << "\n";
        return 1;
    }
    const std::string output = result.str();
    out << output;
    out.flush();
    if (!out) {
        err << "could not write clipboard data to stdout; update remains pending\n";
        return 1;
    }
    Bytes ack;
    if (!exchange(makeClipboardAckRequest(clipboardId), &ack) || !isClipboardAckSuccess(ack)) {
        err << "clipboard data was retrieved but could not be acknowledged\n";
        return 1;
    }
    return 0;
}

}  // namespace logi::flow::cli
