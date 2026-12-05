# Desktop UI and Wayland portals

Launch the Qt 6 desktop UI with:

```bash
./build/logi-flow-ui
```

The UI talks to `logi-flow-cli` over the local TCP control port (`127.0.0.1:59900`) and starts a
managed daemon automatically if none is reachable. It provides a drag-and-drop **topology canvas**,
an **Add computer** dialog (LAN scan or direct IPv4), **Settings** (`Ctrl+,`), **Logs**, and a
**system tray** icon.

## App launcher & Wayland dock icon

On GNOME/Wayland, the dock and window switcher look up the app icon via its desktop entry (`logi-flow-ui.desktop`). To install the launcher and icon for your user:

```bash
install -Dm644 assets/icons/logi-flow.svg ~/.local/share/icons/hicolor/scalable/apps/logi-flow-ui.svg
sed "s|^Exec=.*|Exec=$PWD/build/logi-flow-ui|" assets/logi-flow-ui.desktop \
  > ~/.local/share/applications/logi-flow-ui.desktop
gtk-update-icon-cache -f -t ~/.local/share/icons/hicolor 2>/dev/null || true
update-desktop-database ~/.local/share/applications 2>/dev/null || true
```

## Device permissions

- **HID++ host switching**: requires read/write access to `/dev/hidraw*` (configure udev rules for
  your Logitech receiver or device).
- **Evdev edge detection (X11)**: reads `/dev/input/event*`; add your user to the `input` group
  and re-login:
  ```bash
  sudo usermod -aG input "$USER"
  ```
  Wayland portal edge detection does **not** require the `input` group.

## Wayland edge detection (InputCapture portal)

On Wayland, select **Portal (desktop consent)** in **Settings**:

- The main **Flow** toggle controls both the Flow service and automatic screen-edge switching.
- Capture arms only when a peer is ready/paired/enabled, its edge placement is known, and the
  daemon confirms the mouse is local.
- **InputCapture v2** requests remembered pointer approval (`persist_mode=2`) and rotates its
  single-use restore token in an owner-only file at
  `$XDG_CONFIG_HOME/LogiFlowLinux/portal-input-capture/restore.json` (never written to logs or
  IPC). **InputCapture v1** prompts once per app session.
- After a peer return or fresh local confirmation, the first edge activation acts as a no-switch
  bounce guard before normal switching resumes. Permission loss, layout changes, or helper errors
  pause automation safely until you toggle **Flow** off and on.
- Supports one portal screen zone and runs capture in an isolated helper process, off the daemon's
  Flow TCP loop.
- Built when `Qt6DBus` is available and `LOGI_FLOW_UI_PORTAL=ON` (default); requires `libei.so.1`
  (`libei1`) at runtime. Set `-DLOGI_FLOW_UI_PORTAL=OFF` to build without portal support.
- The evdev backend authorizes switches only with native-X11 cursor confirmation—never raw-delta
  estimates or stale Wayland cursor coordinates.

Test portal edge detection independently without daemon, HID, or clipboard operations:

```bash
./build/logi-flow-ui --edge-test-only
```

## Wayland clipboard (Clipboard portal)

With portal support enabled, native Wayland uses an independent **Clipboard portal** backend
(separate from InputCapture):

- Requests clipboard-only RemoteDesktop access with **zero input devices** and no screen capture;
  unexpected input/screen grants are rejected.
- When Flow is on at startup, the UI sequences clipboard approval once before pointer approval
  (opt out in **Settings** via **Set up clipboard sharing at startup**). Denial, cancellation,
  reconnects, or permission loss never trigger automatic retry loops.
- Consent is session-only; restarting the UI or disabling background clipboard closes the session.
- Supports plain text, URI lists, and GNOME copied-file lists with bounded asynchronous FD
  transfers (2 MiB local selection cap, 5 s transfer timeout).
- Qt-only builds (`-DLOGI_FLOW_UI_PORTAL=OFF` or without `Qt6DBus`) keep Qt's Wayland focus
  limitation and do not provide unattended background clipboard sync.
