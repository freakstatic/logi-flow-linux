// SPDX-License-Identifier: GPL-2.0-or-later
//
// thekogans_compat.h — compatibility shims for the thekogans submodule
// on Linux.  Force-included via -include so we don't have to edit the
// submodule source files.
//
// Currently provides:
//   - pthread_threadid_np() shim (macOS-only function used by
//     thekogans/util/Thread.h to query the current thread id).
//   - gethostuuid() shim (macOS-only function used by
//     thekogans/util/SystemInfo.cpp to get the machine UUID).

#pragma once

#include <sys/syscall.h>
#include <unistd.h>

// macOS-only function; provide a Linux equivalent so thekogans/util/Thread.h
// compiles without modification.
#ifndef pthread_threadid_np
static inline void pthread_threadid_np(unsigned long /* thread */, unsigned long* id) {
    *id = (unsigned long)syscall(SYS_gettid);
}
#endif

// macOS-only uuid_t / gethostuuid() used by SystemInfo.cpp.  Linux
// equivalent reads /etc/machine-id.  See gethostuuid_compat.h for
// details.  This is needed by all thekogans TUs that include
// SystemInfo.cpp, not just Xlib-enabled ones.
#ifdef __linux__
#include "thekogans/util/os/linux/gethostuuid_compat.h"
#endif
