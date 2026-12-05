# LogiFlow for Linux

**Logitech Flow interoperability for Linux.** Connects Linux machines to computers running the
official **Logi Options+** app, enabling Easy-Switch host switching and clipboard sharing over LAN.

<p align="center">
<img width="857" height="765" alt="image" src="https://github.com/user-attachments/assets/e28b871c-b046-43a7-8d06-215c635262b5" />
</p>

Includes a reusable C++20 library, a standalone CLI/daemon, and a Qt 6 desktop UI. Focused on Flow
interoperability rather than full Options+ device configuration; host switching uses Logitech
devices' HID++ / Easy-Switch capabilities.

**[Feature status](#feature-status)** · **[Build](#build-and-test)** ·
**[Get started](#get-started)** · **[CLI examples](#cli-examples)** ·
**[Documentation](#documentation)**

Protocol research lives in the companion repository:
**[logi-flow-protocol-re](https://github.com/freakstatic/logi-flow-protocol-re)**.

## Modules

| Module | Target / binary | Responsibility |
| --- | --- | --- |
| **Library** | `LogiFlow::Session`, `LogiFlow::Protocol` | Native C++20 Flow codecs, OpenSSL crypto, session lifecycle, host handoff, and clipboard exchange. |
| **CLI / daemon** | `logi-flow-cli` | LAN discovery, pairing, persistent state, HID++ switching, and local TCP control API. |
| **Desktop UI** | `logi-flow-ui` | Qt 6 topology canvas, tray icon, screen-edge detection (evdev or Wayland portal), and desktop clipboard sync. |

## Feature status

Under active development. Tested primarily with **MX Master 3** and **MX Keys** against Windows
**Logi Options+**.

| Feature | Status | Notes |
| --- | --- | --- |
| LAN discovery & saved-peer reconnect | Working | Discovers peers and reconnects saved pairings automatically on startup. |
| Encrypted Flow sessions | Working | Native OpenSSL `libcrypto` bootstrap and X25519/Marconi key derivation. |
| Mouse host switching | Working | Verified with MX Master 3 via HID++ ChangeHost. |
| Linked-keyboard host switching | Partial | Rapid Windows → Linux returns can occasionally leave the keyboard on Windows. |
| Text & regular-file clipboard | Wire verified; Wayland portal experimental | Wayland uses an independent Clipboard portal session; Qt-only builds are focus-limited on Wayland. |
| Three computers (Linux + two peers) | Experimental | Multi-peer sessions, placement, and selective removal verified offline; live 3-host interop not yet verified. |
| Fresh pairing & removal / re-pairing | Experimental | Working in tested scenarios; edge cases still being refined. |
| Qt 6 desktop UI & Wayland edges | Working / experimental edges | Drag-and-drop topology, Settings, Logs, tray, and InputCapture portal edges. |
| Folders, symlinks & rich clipboard formats | Not implemented | Regular files in mixed selections still upload; no directories, native images, HTML, or RTF. |

## Requirements

- Linux, CMake 3.16+, Ninja, and a C++20 compiler (tested with **GCC 15** and **Clang 21**).
- OpenSSL (`libcrypto`), `zlib`, and pthreads.
- **Qt 6** (`Widgets`, `Network`, and optional `DBus`) for the UI only; library and CLI builds need
  no Qt, X11, or Wayland libraries.
- Optional runtime **`libei1`** (`libei.so.1`) for Wayland InputCapture portal edge detection.

On Debian or Ubuntu:

```bash
sudo apt install build-essential cmake ninja-build libssl-dev zlib1g-dev qt6-base-dev libei1
```

## Build and test

```bash
cmake -S . -B cmake -G Ninja
cmake --build cmake -j2
ctest --test-dir cmake --output-on-failure
```

Binaries and static libraries are written to `build/` (override with `-DLOGI_BIN_DIR=/path`).
Verify formatting with `cmake --build cmake --target format-check`. See
[docs/library.md](docs/library.md) for all CMake build options and library-only installation.

> **Tip:** After a distribution or compiler upgrade, use a fresh CMake build directory and check
> that no stale OpenSSL build under `/usr/local` shadows the system headers/libraries.

## Network ports

- **UDP `59870`** — broadcast peer discovery
- **UDP `59871`** — directed discovery / ping
- **TCP `59869`** — encrypted Flow tunnel
- **TCP `127.0.0.1:59900`** *(local only)* — daemon control API

## Get started

```bash
# 1. Guided device setup (use --dry-run to preview)
./build/logi-flow-cli setup

# 2. Start the daemon (saved peers reconnect automatically)
./build/logi-flow-cli daemon

# 3. Pair from another terminal (replace with peer IP; Flow pairing must be open on peer)
./build/logi-flow-cli pair --peer 192.168.1.20
```

Or launch the desktop UI (it starts a managed daemon automatically if none is running):

```bash
./build/logi-flow-ui
```

See [docs/desktop-ui.md](docs/desktop-ui.md) for `/dev/hidraw*` and `input` group permissions,
Wayland InputCapture/Clipboard portals, and `--edge-test-only`.

## CLI examples

Every command supports `--help` / `-h`, and `logi-flow-cli help <command>` prints detailed usage.

```bash
./build/logi-flow-cli status --watch
./build/logi-flow-cli scan --timeout-ms 3000
./build/logi-flow-cli switch right
./build/logi-flow-cli place DESKTOP-HOST left
./build/logi-flow-cli clipboard "hello from Linux"
./build/logi-flow-cli clipboard --pull
./build/logi-flow-cli hid-list
./build/logi-flow-cli hid-switch --channel 2 --dry-run
```

**Channel numbering:** `setup --channel` and `daemon --flow-channel` use **0-based Flow protocol
slots** (`0` = Easy-Switch 1). `hid-switch --channel` uses **1-based Easy-Switch buttons** (`1..3`);
use `--host-index 0..255` for raw 0-based HID++ indices.

## Documentation

- [Desktop UI & Wayland portals](docs/desktop-ui.md) — permissions, InputCapture & Clipboard portals, and `--edge-test-only`.
- [Daemon control protocol](docs/control-protocol.md) — local TCP commands, status fields, and clipboard IPC.
- [C++20 library & packaging](docs/library.md) — CMake install/embedding, build options, and `LogiFlow::Session` / `LogiFlow::Protocol` APIs ([example](examples/SessionPeer.cpp)).
- [Third-party notices](docs/third-party-notices.md) — dependency license notices.
- [Protocol research](https://github.com/freakstatic/logi-flow-protocol-re) — companion reverse-engineering repository.
