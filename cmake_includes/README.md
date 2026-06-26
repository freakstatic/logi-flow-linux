# thekogans Compatibility Shims

This directory contains compatibility shims that allow the upstream
`thekogans` submodules (under `third_party/thekogans/`) to compile on
Linux with modern compilers (clang-21, GCC 12+) without modifying the
submodule working trees.

## Mechanism

The shims are applied via four mechanisms:

1. **Header shadowing** — `cmake_includes/` is placed BEFORE the
   submodule's own include path via
   `target_include_directories(... BEFORE ...)`. When the compiler
   searches for a header, it finds our patched version first.

2. **Source exclusion + stub** — upstream `.cpp` files with
   unfixable bugs are excluded from the source list in
   `third_party/thekogans/CMakeLists.txt` and a stub from
   `cmake_includes/` is compiled instead.

3. **Source injection** — patched `.cpp` files are added to a target
   via `target_sources()` in the root `CMakeLists.txt`.

4. **Force-include** — `thekogans_compat.h` is injected via
   `-include` on every thekogans translation unit, providing
   macOS-only function shims.

## Shim Inventory

### `thekogans_compat.h` (force-included)

| Shim                           | Reason                                                            | Upstream status    |
| ------------------------------ | ----------------------------------------------------------------- | ------------------ |
| `pthread_threadid_np()`        | macOS-only function used by `util/Thread.h`                       | Not fixed upstream |
| `gethostuuid_compat.h` include | macOS-only `uuid_t`/`gethostuuid()` used by `util/SystemInfo.cpp` | Not fixed upstream |

### `stropts.h` (header shadow)

Empty stub for Solaris `<stropts.h>` that `stream/src/Socket.cpp`
includes on Linux. None of the STREAMS primitives are actually called.

### `thekogans/util/SerializableArray.h` (header shadow)

Replaces `factory == DynamicCreatable::FactoryType()` with `!factory`
because `std::function::operator==(function, function)` was removed in
C++20 and is unavailable in libstdc++ 12.

### `thekogans/util/GUID.h` (header shadow)

Re-adds `util::GUID_SIZE` and `util::GUID::Empty` aliases that were
removed in thekogans/util commit `b0e8b765` but are still referenced by
`thekogans/packet/Session.h`. Uses `inline static const` (C++17) to
provide a definition for `GUID::Empty` without needing a separate `.cpp`.

### `thekogans/util/os/linux/XlibUtils.h` (header shadow)

- Fixes `XlibDispays` → `XlibDisplays` typo in class name
- Adds `constexpr` to `MESSAGE_TYPE_NAME` to avoid warnings

### `thekogans/util/src/os/linux/XlibUtils.cpp` (source injection)

- Fixes `XlibDispays` → `XlibDisplays` typo
- Fixes `DisplayGuard` → `XlibDisplayGuard` (undefined type)
- Fixes `LockGuard<SpinLock> guard(SpinLock)` → `guard(spinLok)`
  (was using type name instead of member name)

### `thekogans/crypto/Signer.h` (header shadow)

`Signer::Parameters` inherits from `virtual util::RefCounted` instead
of the removed `util::DynamicCreatable::Parameters`. Removes `override`
from `Apply()` since the base no longer declares it.

### `thekogans/crypto/Verifier.h` (header shadow)

Same pattern as `Signer.h` — `Verifier::Parameters` inherits from
`virtual util::RefCounted`.

### `thekogans/crypto/src/bcrypt.cpp` (source exclusion + stub)

Upstream `bcrypt.cpp`'s `CheckPassword()` calls
`crypto::TimeInsensitiveCompare` which is ambiguous with
`util::TimeInsensitiveCompare` from `StringUtils.h`. The daemon does
not use bcrypt, so a no-op stub is compiled instead. The upstream
source is excluded from the source list in
`third_party/thekogans/CMakeLists.txt`.

## Compiler Flags

| Flag             | Where                            | Why                                                                         | Removable?                                            |
| ---------------- | -------------------------------- | --------------------------------------------------------------------------- | ----------------------------------------------------- |
| `-fpermissive`   | root + `third_party/` CMakeLists | `template<>` specializations in struct scope in `DynamicCreatable.h` macros | No — hard error without it                            |
| `-Wno-error`     | ~~root CMakeLists~~              | ~~downgrade upstream `-Werror`~~                                            | **Removed** — custom CMakeLists doesn't add `-Werror` |
| `-Wno-multichar` | `third_party/` CMakeLists        | thekogans uses multichar constants                                          | No                                                    |

## What Would Eliminate These Shims

If the upstream `thekogans` repositories fixed these issues, the
corresponding shims could be removed:

- **util**: Fix `factory ==` comparison, `XlibDispays` typo, `spinLok`
  bug, `DisplayGuard` undefined type, restore `GUID_SIZE`/`GUID::Empty`
  → eliminates SerializableArray.h, GUID.h, XlibUtils.h, XlibUtils.cpp
- **crypto**: Update `Signer::Parameters`/`Verifier::Parameters` base
  class to match current util → eliminates Signer.h, Verifier.h
- **crypto**: Fix `TimeInsensitiveCompare` ambiguity → eliminates
  bcrypt.cpp stub
- **stream**: Remove `#include <stropts.h>` on Linux → eliminates
  stropts.h stub
- **util**: Provide Linux implementations of `pthread_threadid_np` and
  `gethostuuid` → eliminates thekogans_compat.h
