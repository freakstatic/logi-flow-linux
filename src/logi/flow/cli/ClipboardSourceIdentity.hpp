#pragma once

#include "logi/flow/lib/FlowProtocol.hpp"
#include <sys/stat.h>

namespace logi::flow::cli {

inline void rememberClipboardSource(lib::FileDescriptor& descriptor, const struct stat& st) {
    descriptor.sourceDevice = static_cast<std::uint64_t>(st.st_dev);
    descriptor.sourceInode = static_cast<std::uint64_t>(st.st_ino);
    descriptor.sourceMtimeSeconds = st.st_mtim.tv_sec;
    descriptor.sourceMtimeNanoseconds = st.st_mtim.tv_nsec;
    descriptor.sourceCtimeSeconds = st.st_ctim.tv_sec;
    descriptor.sourceCtimeNanoseconds = st.st_ctim.tv_nsec;
}

inline bool clipboardSourceUnchanged(const lib::FileDescriptor& descriptor, const struct stat& st) {
    return S_ISREG(st.st_mode) && st.st_size >= 0 &&
           static_cast<std::uint64_t>(st.st_size) == descriptor.fileSize &&
           static_cast<std::uint64_t>(st.st_dev) == descriptor.sourceDevice &&
           static_cast<std::uint64_t>(st.st_ino) == descriptor.sourceInode &&
           st.st_mtim.tv_sec == descriptor.sourceMtimeSeconds &&
           st.st_mtim.tv_nsec == descriptor.sourceMtimeNanoseconds &&
           st.st_ctim.tv_sec == descriptor.sourceCtimeSeconds &&
           st.st_ctim.tv_nsec == descriptor.sourceCtimeNanoseconds;
}

} // namespace logi::flow::cli
