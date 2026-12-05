# LogiFlow for Linux

Switch your Logitech mouse and keyboard between Linux and computers running **Logi Options+**.
Move your pointer across a screen edge to switch computers, and share clipboard contents over your
local network.

<p align="center">
<img width="857" height="765" alt="image" src="https://github.com/user-attachments/assets/e28b871c-b046-43a7-8d06-215c635262b5" />
</p>

> **Disclaimer:** LogiFlow for Linux is an unofficial, independent project. It is not affiliated
> with, endorsed by, or supported by Logitech.

**[Get started](#get-started)** · **[Feature status](#feature-status)** ·
**[Build and test](#build-and-test)** · **[CLI setup](#cli-setup)** ·
**[Documentation](#documentation)**

## Get started

1. Download `logi-flow-desktop` (desktop app and CLI) or `logi-flow-cli` (CLI and daemon only)
   from [GitHub Releases](https://github.com/freakstatic/logi-flow-linux/releases/latest).
   The v1.0.0 packages target **Ubuntu 26.04, amd64**. Install one with
   `sudo apt install ./logi-flow-desktop_1.0.0_amd64.deb` (substitute the CLI filename if needed).
   Launch **Logi Flow** from your application menu, or skip to [CLI setup](#cli-setup) for CLI-only use.

   To build and launch the desktop app from source instead, install the [build requirements](#requirements):

   ```bash
   cmake -S . -B cmake -G Ninja
   cmake --build cmake -j2
   ./build/logi-flow-ui
   ```

   The desktop app starts a local Flow service if one isn't already running.

2. Open **Flow** in Logi Options+ on the other computer. In LogiFlow on Linux, select **Add computer**,
   then choose the peer from the search results or enter its IPv4 address.
3. Use the drag-and-drop computer layout to choose which screen edge switches to the peer.

See the [desktop guide](docs/desktop-ui.md) for device permissions, Wayland clipboard and screen-edge
approval, and edge testing.

## Feature status

Under active development. Tested primarily with **MX Master 3** and **MX Keys** against Windows
**Logi Options+**.

| Feature                                       | Status        | Notes                                                                                                                                            |
| --------------------------------------------- | ------------- | ------------------------------------------------------------------------------------------------------------------------------------------------ |
| LAN discovery and saved-peer reconnect        | Working       | Finds computers on the local network and reconnects saved pairings on startup.                                                                   |
| Encrypted Flow sessions                       | Working       | Flow traffic is encrypted between peers.                                                                                                         |
| Mouse host switching                          | Working       | Tested with the MX Master 3.                                                                                                                     |
| Desktop controls                              | Working       | Drag-and-drop computer layout, settings, logs, and a tray icon.                                                                                  |
| Linked-keyboard switching                     | Experimental  | Rapid switches back to Linux can occasionally leave the keyboard on Windows.                                                                     |
| Text and regular-file clipboard sharing       | Experimental  | Verified at the protocol level. Background sharing on Wayland depends on desktop clipboard support and approval; the Qt fallback requires focus. |
| Wayland screen-edge switching                 | Experimental  | Requires desktop InputCapture support and pointer approval.                                                                                      |
| Three computers (Linux + two peers)           | Experimental  | Two simultaneous Windows connections and automatic reconnect after a Linux daemon restart were tested live.                                      |
| Pairing, selective removal, and re-pairing    | Experimental  | Pairing and removal have been tested; re-adding a removed peer can still require starting **Add computer** from Linux.                           |
| Folders, symlinks, and rich clipboard formats | Not supported | Regular files in mixed selections are still transferred. Native images, HTML, and RTF are unsupported.                                           |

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

To build both `.deb` packages on a Debian-based system, install the desktop build requirements and
`dpkg-dev`, then run `bash scripts/build-debs.sh`. It builds in a temporary directory and writes the
packages to `dist/` by default; pass an output directory to override it. The resulting packages use
the architecture and runtime library versions of the build system.

## Network ports

- **UDP `59870`** — broadcast peer discovery
- **UDP `59871`** — directed discovery / ping
- **TCP `59869`** — encrypted Flow tunnel
- **TCP `127.0.0.1:59900`** _(local only)_ — daemon control API

## CLI setup

To pair and run Flow without the desktop app:

```bash
# 1. Guided device setup (use --dry-run to preview)
logi-flow-cli setup

# 2. Start the daemon (saved peers reconnect automatically)
logi-flow-cli daemon

# 3. Pair from another terminal (replace with peer IP; Flow pairing must be open on peer)
logi-flow-cli pair --peer <IP>
```

## CLI examples

Every command supports `--help` / `-h`, and `logi-flow-cli help <command>` prints detailed usage.

```bash
logi-flow-cli status --watch
logi-flow-cli scan --timeout-ms 3000
logi-flow-cli switch right
logi-flow-cli place DESKTOP-HOST left
logi-flow-cli clipboard "hello from Linux"
logi-flow-cli clipboard --pull
logi-flow-cli hid-list
logi-flow-cli hid-switch --channel 2 --dry-run
```

**Channel numbering:** `setup --channel` and `daemon --flow-channel` use **0-based Flow protocol
slots** (`0` = Easy-Switch 1). `hid-switch --channel` uses **1-based Easy-Switch buttons** (`1..3`);
use `--host-index 0..255` for raw 0-based HID++ indices.

## Documentation

LogiFlow for Linux focuses on Flow compatibility rather than full Options+ device configuration. It includes
the `logi-flow-ui` desktop app, the `logi-flow-cli` command-line tool and daemon, and the reusable
`LogiFlow::Session` and `LogiFlow::Protocol` C++20 libraries.

- [Desktop UI & Wayland portals](docs/desktop-ui.md) — permissions, InputCapture & Clipboard portals, and `--edge-test-only`.
- [Daemon control protocol](docs/control-protocol.md) — local TCP commands, status fields, and clipboard IPC.
- [C++20 library & packaging](docs/library.md) — CMake install/embedding, build options, and `LogiFlow::Session` / `LogiFlow::Protocol` APIs ([example](examples/SessionPeer.cpp)).
- [Third-party notices](docs/third-party-notices.md) — dependency license notices.
- [Protocol research](https://github.com/freakstatic/logi-flow-protocol-re) — companion reverse-engineering repository.

## License

LogiFlow for Linux is licensed under the [GNU General Public License, version 3 or later](LICENSE)
(`GPL-3.0-or-later`). See [third-party notices](docs/third-party-notices.md) for dependency licenses.
