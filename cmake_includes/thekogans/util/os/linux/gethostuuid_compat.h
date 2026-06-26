// SPDX-License-Identifier: GPL-2.0-or-later
//
// gethostuuid_compat.h — Linux implementation of macOS's gethostuuid() and
// uuid_t for thekogans/util/SystemInfo.cpp.
//
// macOS has gethostuuid(uuid_t, const struct timespec*) that fills a 16-byte
// UUID and returns 0 on success / -1 on failure.  Linux has no equivalent;
// we read /etc/machine-id and SHA-256 hash it into a stable 16-byte UUID.
// That's enough to satisfy thekogans' "some unique per-host identifier"
// requirement without bringing in libuuid as a build dependency.
//
// We deliberately do NOT link against libuuid; we just need any 16 bytes
// that won't change across reboots of the same machine.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <openssl/sha.h>

// macOS's uuid_t is a 16-byte byte array.
using uuid_t = unsigned char[16];

namespace thekogans_gethostuuid_compat {
    // Compute a stable 16-byte UUID for this host from /etc/machine-id.
    // Returns 0 on success, -1 if /etc/machine-id cannot be read.
    inline int gethostuuid_impl (uuid_t uuid, void* /*wait*/) {
        int fd = ::open ("/etc/machine-id", O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            return -1;
        }
        char buf[128];
        ssize_t n = ::read (fd, buf, sizeof (buf));
        ::close (fd);
        if (n <= 0) {
            return -1;
        }
        // Strip trailing newline if present.
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
                         buf[n - 1] == ' '  || buf[n - 1] == '\t')) {
            --n;
        }
        unsigned char digest[SHA256_DIGEST_LENGTH];
        SHA256 (reinterpret_cast<const unsigned char *> (buf),
                static_cast<size_t> (n), digest);
        std::memcpy (uuid, digest, 16);
        return 0;
    }
}

inline int gethostuuid (uuid_t uuid, void* wait) {
    return thekogans_gethostuuid_compat::gethostuuid_impl (uuid, wait);
}
