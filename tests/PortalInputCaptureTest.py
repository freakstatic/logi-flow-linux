#!/usr/bin/python3
import ctypes as C
import ctypes.util
import json
import os
import sys
import tempfile
import stat
import unittest

try:
    from gi.repository import Gio, GLib
    if not ctypes.util.find_library("ei") or not ctypes.util.find_library("eis"):
        raise ImportError("libei/libeis runtime missing")
except ImportError as error:
    print("SKIP:", error)
    raise SystemExit(77)

BINARY = sys.argv.pop(1)
DEST = "org.freedesktop.portal.Desktop"
PATH = "/org/freedesktop/portal/desktop"
IFACE = "org.freedesktop.portal.InputCapture"
SESSION = "org.freedesktop.portal.Session"
REQUEST = "org.freedesktop.portal.Request"
XML = """<node>
<interface name="org.freedesktop.portal.InputCapture">
 <property name="version" type="u" access="read"/>
 <property name="SupportedCapabilities" type="u" access="read"/>
 <method name="CreateSession"><arg type="s" direction="in"/><arg type="a{sv}" direction="in"/><arg type="o" direction="out"/></method>
 <method name="CreateSession2"><arg type="a{sv}" direction="in"/><arg type="a{sv}" direction="out"/></method>
 <method name="Start"><arg type="o" direction="in"/><arg type="s" direction="in"/><arg type="a{sv}" direction="in"/><arg type="o" direction="out"/></method>
 <method name="GetZones"><arg type="o" direction="in"/><arg type="a{sv}" direction="in"/><arg type="o" direction="out"/></method>
 <method name="SetPointerBarriers"><arg type="o" direction="in"/><arg type="a{sv}" direction="in"/><arg type="aa{sv}" direction="in"/><arg type="u" direction="in"/><arg type="o" direction="out"/></method>
 <method name="ConnectToEIS"><arg type="o" direction="in"/><arg type="a{sv}" direction="in"/><arg type="h" direction="out"/></method>
 <method name="Enable"><arg type="o" direction="in"/><arg type="a{sv}" direction="in"/></method>
 <method name="Disable"><arg type="o" direction="in"/><arg type="a{sv}" direction="in"/></method>
 <method name="Release"><arg type="o" direction="in"/><arg type="a{sv}" direction="in"/></method>
</interface>
<interface name="org.freedesktop.portal.Session"><method name="Close"/></interface>
<interface name="org.freedesktop.portal.Request"><method name="Close"/></interface>
</node>"""


class Eis:

    def __init__(self, missing=False):
        self.lib = C.CDLL(ctypes.util.find_library("eis"))
        pointer = C.c_void_p
        signatures = {
            "eis_new": ([pointer], pointer), "eis_unref": ([pointer], pointer),
            "eis_setup_backend_fd": ([pointer], C.c_int), "eis_backend_fd_add_client": ([pointer], C.c_int),
            "eis_dispatch": ([pointer], None), "eis_get_event": ([pointer], pointer),
            "eis_event_get_type": ([pointer], C.c_int), "eis_event_unref": ([pointer], pointer),
            "eis_event_get_client": ([pointer], pointer), "eis_client_is_sender": ([pointer], C.c_bool),
            "eis_client_connect": ([pointer], None), "eis_client_new_seat": ([pointer, C.c_char_p], pointer),
            "eis_seat_configure_capability": ([pointer, C.c_int], None), "eis_seat_add": ([pointer], None),
            "eis_seat_unref": ([pointer], pointer), "eis_event_get_seat": ([pointer], pointer),
            "eis_seat_ref": ([pointer], pointer),
            "eis_event_seat_has_capability": ([pointer, C.c_int], C.c_bool),
            "eis_seat_new_device": ([pointer], pointer), "eis_device_configure_name": ([pointer, C.c_char_p], None),
            "eis_device_configure_type": ([pointer, C.c_int], None),
            "eis_device_configure_capability": ([pointer, C.c_int], None),
            "eis_device_add": ([pointer], None), "eis_device_resume": ([pointer], None),
            "eis_device_unref": ([pointer], pointer),
            "eis_device_start_emulating": ([pointer, C.c_uint32], None),
            "eis_device_stop_emulating": ([pointer], None),
            "eis_device_remove": ([pointer], None),
        }
        for name, (args, result) in signatures.items():
            function = getattr(self.lib, name)
            function.argtypes, function.restype = args, result
        self.ctx = self.lib.eis_new(None)
        assert self.ctx and self.lib.eis_setup_backend_fd(self.ctx) == 0
        self.missing = missing
        self.bindings = []
        self.device = None
        self.seat = None
        self.device_generations = 0
        self.source = GLib.timeout_add(5, self.pump)

    def fd(self): return self.lib.eis_backend_fd_add_client(self.ctx)

    def pump(self):
        self.lib.eis_dispatch(self.ctx)
        for _ in range(256):
            event = self.lib.eis_get_event(self.ctx)
            if not event: break
            try:
                kind = self.lib.eis_event_get_type(event)
                if kind == 1:
                    client = self.lib.eis_event_get_client(event)
                    assert not self.lib.eis_client_is_sender(client), "Must be a receiver, never an injector"
                    self.lib.eis_client_connect(client)
                    seat = self.lib.eis_client_new_seat(client, b"offline test seat")
                    for cap in ([1] if self.missing else [1, 16, 32]):
                        self.lib.eis_seat_configure_capability(seat, cap)
                    self.lib.eis_seat_add(seat)
                    self.lib.eis_seat_unref(seat)
                elif kind == 3:
                    caps = [cap for cap in (1, 2, 4, 8, 16, 32) if self.lib.eis_event_seat_has_capability(event, cap)]
                    self.bindings.append(caps)
                    assert 4 not in caps, "No keyboard binding"
                    if all(cap in caps for cap in (1, 16, 32)):
                        self.seat = self.lib.eis_seat_ref(self.lib.eis_event_get_seat(event))
                        self.add_pointer()
            finally:
                self.lib.eis_event_unref(event)
        return True

    def add_pointer(self):
        device = self.lib.eis_seat_new_device(self.seat)
        self.lib.eis_device_configure_name(device, b"offline pointer")
        self.lib.eis_device_configure_type(device, 1)
        for cap in (1, 16, 32): self.lib.eis_device_configure_capability(device, cap)
        self.lib.eis_device_add(device)
        self.lib.eis_device_resume(device)
        self.device = device
        self.device_generations += 1
        self.lib.eis_device_unref(device)

    def remove_pointer(self):
        if self.device:
            self.lib.eis_device_remove(self.device)
            self.device = None

    def close(self):
        if self.source:
            GLib.source_remove(self.source)
            self.source = None
        if self.ctx:
            if self.seat:
                self.lib.eis_seat_unref(self.seat)
                self.seat = None
            self.lib.eis_unref(self.ctx)
            self.ctx = None


class NativePortalTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.private = Gio.TestDBus.new(Gio.TestDBusFlags.NONE)
        cls.private.up()

    @classmethod
    def tearDownClass(cls): cls.private.down()

    def setUp(self):
        self.config = tempfile.TemporaryDirectory(prefix="flow-portal-permission-test-")
        self.version = 1
        self.start_count = 0
        self.start_options = []
        self.bus = Gio.DBusConnection.new_for_address_sync(self.private.get_bus_address(),
            Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION, None, None)
        self.bus.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
            GLib.Variant("(su)", (DEST, 0)), None, Gio.DBusCallFlags.NONE, 1000, None)
        self.node = Gio.DBusNodeInfo.new_for_xml(XML)
        self.session = PATH + "/session/offline/one"
        self.ids = [self.bus.register_object(PATH, self.node.interfaces[0], self.method,
            lambda *args: GLib.Variant("u", self.version if args[-1] == "version" else 2), None),
            self.bus.register_object(self.session, self.node.interfaces[1], self.method, None, None)]
        self.calls = []
        self.mode = "success"
        self.side = 1
        self.eis = None
        self.sources = []
        self.callback_errors = []
        self.enable_count = 0
        self.emulating = False
        self.disabled = False
        self.pause_disable_done = False
        self.pending_invocations = []
        self.configuration = 0
        self.barriers = {}
        self.installed_barriers = []
        self.activation_side = 0
        self.custom_zones = None
        self.custom_activation = None
        self.get_zones_delay_ms = 1

    def tearDown(self):
        for source in self.sources:
            if GLib.MainContext.default().find_source_by_id(source): GLib.source_remove(source)
        for number in self.ids: self.bus.unregister_object(number)
        if self.eis: self.eis.close()
        self.bus.close_sync(None)
        self.config.cleanup()

    @property
    def permission_path(self):
        return os.path.join(self.config.name, "LogiOptionsLinux", "portal-input-capture", "restore.json")

    def spawn(self, arguments):
        launcher = Gio.SubprocessLauncher.new(
            Gio.SubprocessFlags.STDIN_PIPE | Gio.SubprocessFlags.STDOUT_PIPE | Gio.SubprocessFlags.STDERR_PIPE)
        launcher.setenv("XDG_CONFIG_HOME", self.config.name, True)
        return launcher.spawnv(arguments)

    def schedule(self, callback, ms=1):
        self.sources.append(GLib.timeout_add(ms, callback))

    def signal(self, sender, name, options):
        self.bus.emit_signal(sender, PATH, IFACE, name,
                             GLib.Variant("(oa{sv})", (self.session, options)))

    def method(self, bus, sender, path, interface, name, parameters, invocation):
        try:
            self.handle(bus, sender, path, interface, name, parameters, invocation)
        except BaseException as error:
            self.callback_errors.append(str(error))
            invocation.return_dbus_error("org.example.OfflineTest", str(error))

    def handle(self, bus, sender, path, interface, name, parameters, invocation):
        values = parameters.unpack() if parameters else ()
        self.calls.append((name, values))
        if name == "CreateSession2":
            assert self.version >= 2
            assert set(values[0]) == {"session_handle_token"}
            if self.mode == "v2-create-error":
                invocation.return_dbus_error("org.example.OfflineTest", "Synthetic create error")
            else:
                invocation.return_value(GLib.Variant("(a{sv})", ({"session_handle": GLib.Variant("o", self.session)},)))
        elif name in ("CreateSession", "Start", "GetZones", "SetPointerBarriers"):
            options = values[2] if name == "Start" else values[1]
            request = PATH + "/request/" + sender[1:].replace(".", "_") + "/" + options["handle_token"]
            self.ids.append(bus.register_object(request, self.node.interfaces[2], self.method, None, None))
            if self.mode == "cancel-pending":
                invocation.return_value(GLib.Variant("(o)", (request,)))
                self.schedule(lambda: self.process.get_stdin_pipe().write_all(b"CANCEL\n", None) and False, 20)
                return
            if name == "Start":
                assert self.version >= 2
                assert values[0] == self.session and values[1] == ""
                assert options["capabilities"] == 2
                assert options["persist_mode"] in (0, 2)
                self.start_count += 1
                self.start_options.append(options)
                if options["persist_mode"] == 2:
                    assert not os.path.exists(self.permission_path), "Consume one-use token before Start"
                if self.mode == "v2-start-error":

                    invocation.return_dbus_error("org.example.OfflineTest", options.get("restore_token", "none"))
                    return
                results = {"capabilities": GLib.Variant("u", 3 if self.mode == "v2-keyboard" else 2),
                           "clipboard_enabled": GLib.Variant("b", self.mode == "v2-clipboard")}
                if options["persist_mode"] == 2 and self.mode != "v2-no-persistence":
                    results["restore_token"] = (GLib.Variant("u", 7) if self.mode == "v2-malformed-token" else
                        GLib.Variant("s", "offline-approval-" + str(self.start_count)))
            elif name == "CreateSession":
                assert self.version == 1
                assert values[1]["capabilities"] == 2
                results = {"session_handle": GLib.Variant("o", self.session), "capabilities": GLib.Variant("u", 2)}
            elif name == "GetZones":
                if self.custom_zones is not None:
                    zones = self.custom_zones
                else:
                    zones = [(1200, 1920, 0, 0)] * (2 if self.mode == "multi-zone" else 1)
                results = {"zones": GLib.Variant("a(uuii)", zones), "zone_set": GLib.Variant("u", 7)}
            else:
                assert values[3] == 7
                self.installed_barriers = list(values[2])
                if self.custom_zones is not None:
                    assert len(values[2]) >= 1
                    seen_ids = set()
                    for barrier in values[2]:
                        identifier = barrier["barrier_id"]
                        assert identifier > 0 and identifier not in seen_ids
                        seen_ids.add(identifier)
                    results = {"failed_barriers": GLib.Variant("au", [1] if self.mode == "reject" else [])}
                else:
                    assert len(values[2]) <= 2
                    expected = [(0, 0, 0, 1919), (1200, 0, 1200, 1919),
                                (0, 0, 1199, 0), (0, 1920, 1199, 1920)]
                    if len(values[2]) == 1 and values[2][0]["barrier_id"] == 1:
                        self.barrier = values[2][0]
                        assert tuple(self.barrier["position"]) == expected[self.side]
                        self.barriers = {self.side: 1}
                    else:
                        assert self.mode.startswith("multi-")
                        assert self.disabled or self.enable_count == 0, "Replace barriers only after Disable"
                        barriers = {}
                        configurations = set()
                        for barrier in values[2]:
                            identifier = barrier["barrier_id"]
                            configuration, side = divmod(identifier - 1, 4)
                            assert configuration > 0 and side not in barriers
                            assert tuple(barrier["position"]) == expected[side]
                            configurations.add(configuration)
                            barriers[side] = identifier
                        assert len(configurations) <= 1
                        self.barriers = barriers
                        self.configuration = next(iter(configurations), self.configuration + 1)
                    results = {"failed_barriers": GLib.Variant("au", [1] if self.mode == "reject" else [])}
                if self.mode == "invalid-barrier-result": results["failed_barriers"] = GLib.Variant("s", "bad")
            invocation.return_value(GLib.Variant("(o)", (request,)))
            if name == "Start" and self.mode == "v2-cancel-start":
                self.schedule(lambda: (self.command("CANCEL"), False)[1], 20)
                return
            if name == "SetPointerBarriers" and self.configuration:
                if self.mode.startswith("multi-pause-configuration"):
                    self.schedule(lambda: (self.command("PAUSE"), False)[1], 5)
                if self.mode in ("multi-barrier-hung", "multi-pause-configuration-hung"):
                    return
            def respond():
                bus.emit_signal(sender, request, REQUEST, "Response", GLib.Variant("(ua{sv})",
                    (1 if self.mode == "denied" or (self.mode == "v2-denied" and name == "Start") else 0, results)))
                return False
            delay = 600 if name == "Start" and self.mode == "v2-delay-start" else 1
            if name == "GetZones":
                delay = self.get_zones_delay_ms
            if name == "SetPointerBarriers" and self.configuration and self.mode == "multi-pause-configuration":
                delay = 80
            self.schedule(respond, delay)
        elif name == "ConnectToEIS":
            if self.eis: self.eis.close()
            self.eis = Eis(self.mode == "missing-capability")
            fd = self.eis.fd()
            descriptors = Gio.UnixFDList.new()
            index = descriptors.append(fd)
            os.close(fd)
            invocation.return_value_with_unix_fd_list(GLib.Variant("(h)", (index,)), descriptors)
        elif name == "Release" and (self.mode == "release-error" or
                (self.mode == "continuous-release-error" and self.enable_count == 2)):
            invocation.return_dbus_error("org.example.OfflineTest", "Synthetic release error")
        elif name == "Release" and self.mode == "pause-release" and self.enable_count == 1:
            if self.emulating:
                self.eis.lib.eis_device_stop_emulating(self.eis.device)
                self.emulating = False
                self.signal(sender, "Deactivated", {"activation_id": GLib.Variant("u", 17)})
            self.command("PAUSE")
            self.schedule(lambda: (invocation.return_value(None), False)[1], 50)
        elif name == "Enable" and self.mode == "pause-enable" and self.enable_count == 0:
            self.enable_count += 1
            self.disabled = False
            self.schedule(lambda: (self.command("PAUSE"), False)[1], 5)
            self.schedule(lambda: (invocation.return_value(None), False)[1], 80)
        elif name == "Disable" and self.mode == "pause-enable" and not self.pause_disable_done:
            self.pause_disable_done = True

            self.signal(sender, "Activated", {"activation_id": GLib.Variant("u", 17),
                "barrier_id": GLib.Variant("u", 1),
                "cursor_position": GLib.Variant("(dd)", (1200., 959.5))})
            self.eis.lib.eis_device_start_emulating(self.eis.device, 17)
            self.emulating = True
            def disabled():
                self.disabled = True
                self.eis.lib.eis_device_stop_emulating(self.eis.device)
                self.emulating = False
                invocation.return_value(None)
                return False
            self.schedule(disabled, 40)
        elif name == "Disable" and self.mode == "pause-disable-error":
            invocation.return_dbus_error("org.example.OfflineTest", "Synthetic disable error")
        elif name == "Disable" and self.mode == "pause-disable-hung":
            self.pending_invocations.append(invocation)
        else:
            cycling = self.mode in ("device-recreated", "device-not-restored")
            if name == "Release" and self.emulating:
                self.eis.lib.eis_device_stop_emulating(self.eis.device)
                self.emulating = False
                self.signal(sender, "Deactivated", {"activation_id": GLib.Variant("u", 16 + self.enable_count)})
            if name == "Disable" and cycling:
                self.eis.remove_pointer()
            if name == "Disable":
                self.disabled = True
            invocation.return_value(None)
            if name == "Enable":
                self.enable_count += 1
                generation = self.enable_count
                self.disabled = False
                if cycling and not self.eis.device:
                    if self.mode == "device-not-restored": return
                    self.schedule(lambda: (self.eis.add_pointer(), False)[1], 60)
                def activate():
                    if self.disabled or self.enable_count != generation: return False
                    if self.enable_count == 1 and self.mode in (
                            "pause-idle", "pause-disable-error", "pause-disable-hung"):
                        return False
                    if self.mode == "cancel":
                        self.process.get_stdin_pipe().write_all(b"CANCEL\n", None)
                    elif self.mode in ("ZonesChanged", "Disabled", "Deactivated"):
                        self.signal(sender, self.mode, {})
                    elif self.mode == "Closed":
                        bus.emit_signal(sender, self.session, SESSION, "Closed", None)
                    else:
                        points = [(0., 959.5), (1200., 959.5), (599.5, 0.), (599.5, 1920.)]
                        activation = 16 + self.enable_count
                        if self.custom_activation is not None:
                            barrier, point = self.custom_activation(self.installed_barriers, self.enable_count)
                        else:
                            side = self.activation_side if self.mode.startswith("multi-") else self.side
                            barrier = self.barriers.get(side, 1)
                            if self.mode == "multi-stale": barrier = 1
                            point = points[side]
                        options = {"activation_id": GLib.Variant("u", activation), "barrier_id": GLib.Variant("u", barrier),
                                   "cursor_position": GLib.Variant("(dd)", point)}
                        if self.mode == "invalid-position": options["cursor_position"] = GLib.Variant("s", "bad")
                        self.signal(sender, "Activated", options)
                        self.eis.lib.eis_device_start_emulating(self.eis.device, activation)
                        self.emulating = True
                    return False
                self.schedule(activate, 120 if cycling else 20)

    def trial(self, mode="success", side=1):
        self.mode, self.side = mode, side
        self.process = self.spawn([BINARY, "--portal-edge-helper", str(side)])
        loop = GLib.MainLoop()
        def finished(process, result):
            process.wait_finish(result)
            loop.quit()
        self.process.wait_async(None, finished)
        timed_out = []
        def deadline():
            timed_out.append(True)
            self.process.force_exit()
            return False
        timer = GLib.timeout_add(5000, deadline)
        loop.run()
        if GLib.MainContext.default().find_source_by_id(timer): GLib.source_remove(timer)
        stdout = self.process.get_stdout_pipe().read_bytes(65536, None).get_data().decode()
        stderr = self.process.get_stderr_pipe().read_bytes(65536, None).get_data().decode()
        rows = [json.loads(line) for line in stdout.splitlines()]
        self.assertFalse(timed_out, (stdout, stderr, self.calls))
        self.assertFalse(self.callback_errors, self.callback_errors)
        return rows

    def test_success_each_side_and_complete_pointer_handshake(self):

        for side in range(4):
            if side:
                self.tearDown(); self.setUp()
            rows = self.trial(side=side)
            edges = [r for r in rows if r["event"] == "edge"]
            self.assertEqual(edges, [{"event": "edge", "side": side, "position": .5}], rows)
            self.assertTrue(self.process.get_successful())
            self.assertEqual(self.eis.bindings[0], [1, 16, 32])
            self.assertTrue(all(caps in ([1, 16, 32], []) for caps in self.eis.bindings))
            names = [name for name, args in self.calls]
            self.assertEqual(names[-3:], ["Release", "Disable", "Close"])

    def test_lifecycle_failures_never_emit_edges(self):
        modes = ["denied", "reject", "invalid-barrier-result", "multi-zone", "missing-capability", "invalid-position", "release-error",
                 "ZonesChanged", "Disabled", "Deactivated", "Closed", "cancel", "cancel-pending"]
        for index, mode in enumerate(modes):
            with self.subTest(mode=mode):
                if index:
                    self.tearDown(); self.setUp()
                rows = self.trial(mode)
                self.assertFalse(any(row["event"] == "edge" for row in rows), rows)
                self.assertFalse(self.process.get_successful(), rows)
                if mode in ("denied", "reject", "invalid-barrier-result", "multi-zone", "missing-capability", "cancel-pending"):
                    self.assertNotIn("Enable", [name for name, args in self.calls])

    def continuous_trial(self, handler, mode="success", guard=False, timeout=5000, remember=False, prepare=False):
        self.mode = mode
        arguments = [BINARY, "--portal-edge-helper-continuous", "1"] + (["guard"] if guard else [])
        if remember: arguments.append("remember")
        if prepare: arguments.append("prepare")
        self.process = self.spawn(arguments)
        loop = GLib.MainLoop()
        stream = Gio.DataInputStream.new(self.process.get_stdout_pipe())
        rows, done, timed_out = [], set(), []
        def finish_if_done():
            if len(done) == 2: loop.quit()
        def line_read(stream, result):
            try:
                line, length = stream.read_line_finish_utf8(result)
                if line is None:
                    done.add("stdout"); finish_if_done(); return
                row = json.loads(line)
                rows.append(row)
                handler(row)
                stream.read_line_async(GLib.PRIORITY_DEFAULT, None, line_read)
            except BaseException as error:
                self.callback_errors.append(str(error))
                self.process.force_exit(); loop.quit()
        def finished(process, result):
            process.wait_finish(result)
            done.add("process"); finish_if_done()
        def deadline():
            timed_out.append(True); self.process.force_exit(); return False
        stream.read_line_async(GLib.PRIORITY_DEFAULT, None, line_read)
        self.process.wait_async(None, finished)
        timer = GLib.timeout_add(timeout, deadline)
        loop.run()
        if GLib.MainContext.default().find_source_by_id(timer): GLib.source_remove(timer)
        self.assertFalse(timed_out, (rows, self.calls))
        self.assertFalse(self.callback_errors, self.callback_errors)
        self.stderr = self.process.get_stderr_pipe().read_bytes(65536, None).get_data().decode()
        return rows

    def command(self, text): self.process.get_stdin_pipe().write_all(text.encode() + b"\n", None)

    def test_continuous_reuses_consent_and_guards_return(self):
        edges = []
        def handler(row):
            if row["event"] in ("edge", "guarded"):
                self.assertEqual(self.calls[-1][0], "Disable", "Must release/disable before notifying UI")
            if row["event"] == "edge":
                edges.append(row)
                self.command("RESUME_GUARD" if len(edges) == 1 else "CANCEL")
            elif row["event"] == "guarded":
                release = [args for name, args in self.calls if name == "Release"][-1]
                self.assertEqual(tuple(release[1]["cursor_position"]), (1167., 959.5))
                self.command("RESUME")
        rows = self.continuous_trial(handler)
        self.assertEqual(len(edges), 2, rows)
        self.assertEqual(sum(row["event"] == "guarded" for row in rows), 1, rows)
        names = [name for name, args in self.calls]
        for name in ("CreateSession", "GetZones", "ConnectToEIS", "SetPointerBarriers"):
            self.assertEqual(names.count(name), 1, names)
        self.assertEqual(names.count("Enable"), 3, names)
        self.assertEqual(names.count("Release"), 3, names)
        self.assertEqual(names[-1], "Close")

    def test_continuous_cleanup_failure_never_reports_second_edge(self):
        edges = []
        def handler(row):
            if row["event"] == "edge":
                edges.append(row); self.command("RESUME")
        self.continuous_trial(handler, "continuous-release-error")
        self.assertEqual(len(edges), 1)
        self.assertFalse(self.process.get_successful())

    def test_continuous_initial_return_guard(self):
        events = []
        def handler(row):
            if row["event"] == "guarded":
                events.append("guarded"); self.command("RESUME")
            elif row["event"] == "edge":
                events.append("edge"); self.command("CANCEL")
        self.continuous_trial(handler, guard=True)
        self.assertEqual(events, ["guarded", "edge"])

    def test_pause_reuses_consent_across_idle_release_and_enable_races(self):
        for index, mode in enumerate(("pause-idle", "pause-release", "pause-enable")):
            with self.subTest(mode=mode):
                if index: self.tearDown(); self.setUp()
                events = []
                def handler(row):
                    event = row["event"]
                    if event == "armed" and mode == "pause-idle" and self.enable_count == 1:
                        self.command("PAUSE")
                    elif event == "paused":
                        events.append(event)
                        self.assertEqual(self.calls[-1][0], "Disable")
                        self.assertNotIn("Close", [name for name, args in self.calls])
                        self.assertEqual(self.enable_count, 1)
                        self.schedule(lambda: (self.command("RESUME_GUARD"), False)[1], 100)
                    elif event == "guarded":
                        events.append(event)
                        self.command("RESUME")
                    elif event == "edge":
                        events.append(event)
                        self.command("CANCEL")
                rows = self.continuous_trial(handler, mode)
                self.assertEqual(events, ["paused", "guarded", "edge"], rows)
                names = [name for name, args in self.calls]
                self.assertEqual(names.count("CreateSession"), 1)
                self.assertEqual(names.count("ConnectToEIS"), 1)
                self.assertEqual(names.count("Enable"), 3)
                self.assertEqual(names[-1], "Close")

    def test_pause_cleanup_failures_remain_bounded_and_never_report_edges(self):
        for index, mode in enumerate(("pause-disable-error", "pause-disable-hung")):
            with self.subTest(mode=mode):
                if index: self.tearDown(); self.setUp()
                def handler(row):
                    if row["event"] == "armed": self.command("PAUSE")
                rows = self.continuous_trial(handler, mode, timeout=2500)
                self.assertFalse(any(row["event"] in ("edge", "guarded", "paused") for row in rows), rows)
                self.assertFalse(self.process.get_successful())

    def test_permission_or_layout_loss_while_ownership_paused_is_not_retried(self):
        for index, signal in enumerate(("Disabled", "ZonesChanged", "Closed")):
            with self.subTest(signal=signal):
                if index: self.tearDown(); self.setUp()
                def handler(row):
                    if row["event"] == "armed": self.command("PAUSE")
                    elif row["event"] == "paused":
                        if signal == "Closed":
                            self.bus.emit_signal(None, self.session, SESSION, "Closed", None)
                        else: self.signal(None, signal, {})
                rows = self.continuous_trial(handler, "pause-idle")
                self.assertEqual(sum(row["event"] == "paused" for row in rows), 1, rows)
                self.assertFalse(any(row["event"] in ("edge", "guarded") for row in rows), rows)
                self.assertFalse(self.process.get_successful())
                self.assertEqual(self.enable_count, 1)

    def test_continuous_revocation_while_paused_closes_session(self):
        def handler(row):
            if row["event"] == "edge": self.signal(None, "Disabled", {})
        rows = self.continuous_trial(handler)
        self.assertEqual(sum(row["event"] == "edge" for row in rows), 1)
        self.assertEqual(self.enable_count, 1)
        self.assertFalse(self.process.get_successful())

    def test_continuous_device_recreated_between_cycles(self):
        events = []
        def handler(row):
            if row["event"] not in ("edge", "guarded"): return
            events.append(row["event"])
            command = "RESUME_GUARD" if len(events) == 1 else "RESUME" if len(events) == 2 else "CANCEL"

            self.schedule(lambda: (self.command(command), False)[1], 80)
        self.continuous_trial(handler, "device-recreated")
        self.assertEqual(events, ["edge", "guarded", "edge"])
        self.assertEqual(self.eis.device_generations, 3)
        self.assertEqual(sum(name == "CreateSession" for name, args in self.calls), 1)
        self.assertEqual(sum(name == "ConnectToEIS" for name, args in self.calls), 1)

    def test_continuous_pointer_not_restored_has_bounded_resume(self):
        edges = []
        def handler(row):
            if row["event"] == "edge":
                edges.append(row)
                self.schedule(lambda: (self.command("RESUME"), False)[1], 80)
        rows = self.continuous_trial(handler, "device-not-restored", timeout=15000)
        self.assertEqual(len(edges), 1, rows)
        self.assertEqual(self.enable_count, 2)
        self.assertFalse(self.process.get_successful())

    def stop_after_edge(self, row):
        if row["event"] == "edge": self.command("CANCEL")

    def test_startup_consent_does_not_enable_capture_before_resume(self):
        for version in (1, 2):
            with self.subTest(version=version):
                if version == 2: self.tearDown(); self.setUp()
                self.version = version
                events = []
                def handler(row):
                    if row["event"] == "ready":
                        events.append("ready")
                        self.assertEqual(self.enable_count, 0)
                        self.schedule(lambda: (self.command("RESUME_GUARD"), False)[1], 80)
                    elif row["event"] == "guarded":
                        events.append("guarded"); self.command("RESUME")
                    elif row["event"] == "edge":
                        events.append("edge"); self.command("CANCEL")
                self.continuous_trial(handler, remember=True, guard=True, prepare=True)
                self.assertEqual(events, ["ready", "guarded", "edge"])
                self.assertEqual(self.enable_count, 2)

    def test_cancel_prepared_approval_never_enables_capture(self):
        def handler(row):
            if row["event"] == "ready": self.command("CANCEL")
        rows = self.continuous_trial(handler, prepare=True)
        self.assertEqual(self.enable_count, 0)
        self.assertFalse(any(r["event"] in ("armed", "edge", "guarded") for r in rows))

    def test_two_barriers_and_reconfiguration_reuse_one_pointer_session(self):
        events = []
        def handler(row):
            event = row["event"]
            if event == "ready":
                self.command("CONFIG 7 0,1")
            elif event == "configured":
                self.assertEqual(self.enable_count, 0 if row["configuration"] == "7" else 3)
                self.activation_side = 0 if row["configuration"] == "7" else 2
                self.command("RESUME")
            elif event == "edge":
                self.assertEqual(self.calls[-1][0], "Disable", "Release+Disable precede every routed edge")
                events.append((row["side"], row["configuration"], row["barrierId"]))
                if len(events) == 1:
                    self.activation_side = 1
                    self.command("RESUME_GUARD")
                elif len(events) == 2:
                    self.command("CONFIG 8 2,3")
                else:
                    self.command("CANCEL")
            elif event == "guarded":
                self.assertEqual(row["configuration"], "7")
                self.assertEqual(self.calls[-1][0], "Disable")
                self.command("RESUME")
        rows = self.continuous_trial(handler, "multi-barriers", prepare=True)
        self.assertEqual(events, [(0, "7", 29), (1, "7", 30), (2, "8", 35)], rows)
        names = [name for name, args in self.calls]
        self.assertEqual(names.count("CreateSession"), 1)
        self.assertEqual(names.count("ConnectToEIS"), 1)
        self.assertEqual(names.count("SetPointerBarriers"), 3)
        self.assertEqual(self.eis.bindings[0], [1, 16, 32])
        self.assertEqual(sum(r["event"] == "guarded" for r in rows), 1)

    def test_reconfiguration_after_idle_disable_not_new_permission(self):
        configured = []
        def handler(row):
            event = row["event"]
            if event == "ready": self.command("CONFIG 1 0,1")
            elif event == "configured":
                configured.append(row["configuration"])
                self.activation_side = 0 if len(configured) == 1 else 2
                self.command("RESUME")
            elif event == "armed" and len(configured) == 1:
                self.command("PAUSE")
            elif event == "paused":
                self.assertEqual(self.calls[-1][0], "Disable")
                self.command("CONFIG 2 2,3")
            elif event == "edge":
                self.assertEqual(row["side"], 2)
                self.assertEqual(row["configuration"], "2")
                self.command("CANCEL")
        rows = self.continuous_trial(handler, "multi-barriers", prepare=True)
        self.assertEqual(configured, ["1", "2"])
        self.assertEqual(sum(r["event"] == "edge" for r in rows), 1)
        self.assertEqual(sum(name == "CreateSession" for name, _ in self.calls), 1)

    def test_stale_barrier_and_hung_replacement_never_report_edge(self):
        for index, mode in enumerate(("multi-stale", "multi-barrier-hung", "multi-pause-configuration-hung")):
            with self.subTest(mode=mode):
                if index: self.tearDown(); self.setUp()
                def handler(row):
                    if row["event"] == "ready": self.command("CONFIG 1 0,1")
                    elif row["event"] == "configured": self.command("RESUME")
                rows = self.continuous_trial(handler, mode, prepare=True, timeout=2500)
                self.assertFalse(any(r["event"] in ("edge", "guarded") for r in rows), rows)
                self.assertFalse(self.process.get_successful())
                self.assertEqual(sum(name == "CreateSession" for name, _ in self.calls), 1)

    def test_ownership_pause_racing_reconfiguration_keeps_cleanup_bounded(self):
        events = []
        def handler(row):
            event = row["event"]
            if event == "ready": self.command("CONFIG 1 0,1")
            elif event == "configured":
                events.append(event)
                self.assertEqual(self.enable_count, 0)
            elif event == "paused":
                events.append(event)
                self.command("RESUME_GUARD")
            elif event == "guarded":
                events.append(event)
                self.command("CANCEL")
        rows = self.continuous_trial(handler, "multi-pause-configuration", prepare=True)
        self.assertEqual(events, ["configured", "paused", "guarded"], rows)
        self.assertFalse(any(r["event"] == "edge" for r in rows))
        self.assertEqual(sum(name == "CreateSession" for name, _ in self.calls), 1)

    def test_duplicate_or_unbounded_sides_fail_closed_without_capture(self):
        for index, command in enumerate(("CONFIG 1 0,0", "CONFIG 1 0,1,2", "CONFIG 0 0,1")):
            with self.subTest(command=command):
                if index: self.tearDown(); self.setUp()
                def handler(row):
                    if row["event"] == "ready": self.command(command)
                rows = self.continuous_trial(handler, "multi-barriers", prepare=True)
                self.assertFalse(any(r["event"] in ("edge", "guarded", "armed") for r in rows))
                self.assertEqual(self.enable_count, 0)
                self.assertFalse(self.process.get_successful())

    def test_unexpected_activation_while_prepared_never_reports_an_edge(self):
        def handler(row):
            if row["event"] == "ready":
                self.signal(None, "Activated", {"activation_id": GLib.Variant("u", 17),
                    "barrier_id": GLib.Variant("u", 1), "cursor_position": GLib.Variant("(dd)", (1200., 959.5))})
        rows = self.continuous_trial(handler, prepare=True)
        self.assertEqual(self.enable_count, 0)
        self.assertFalse(any(r["event"] in ("armed", "edge", "guarded") for r in rows))
        self.assertFalse(self.process.get_successful())

    def test_v1_remember_falls_back_without_permission_storage(self):
        rows = self.continuous_trial(self.stop_after_edge, remember=True)
        self.assertEqual(sum(r["event"] == "edge" for r in rows), 1)
        self.assertNotIn("CreateSession2", [name for name, args in self.calls])
        self.assertNotIn("Start", [name for name, args in self.calls])
        self.assertFalse(os.path.exists(self.permission_path))
        self.assertIn("v1", json.dumps(rows))

    def test_v2_nonpersistent_does_not_read_or_write_approval(self):
        self.version = 2
        os.makedirs(os.path.dirname(self.permission_path))
        original = json.dumps({"version": 1, "restore_token": "offline-unused-token"})
        with open(self.permission_path, "w") as target: target.write(original)
        self.continuous_trial(self.stop_after_edge)
        self.assertEqual(self.start_options[0]["persist_mode"], 0)
        self.assertNotIn("restore_token", self.start_options[0])
        with open(self.permission_path) as source: self.assertEqual(source.read(), original)
        self.assertNotIn("CreateSession", [name for name, args in self.calls])

    def test_v2_one_shot_never_requests_remembered_approval(self):
        self.version = 2
        rows = self.trial()
        self.assertEqual(self.start_options[0]["persist_mode"], 0)
        self.assertNotIn("restore_token", self.start_options[0])
        self.assertFalse(os.path.exists(self.permission_path))
        self.assertEqual(sum(r["event"] == "edge" for r in rows), 1)
        self.assertTrue(self.process.get_successful())

    def test_v2_remembers_and_rotates_token_across_helpers(self):
        self.version = 2
        rows = self.continuous_trial(self.stop_after_edge, remember=True)
        with open(self.permission_path) as source: first = json.load(source)["restore_token"]
        self.assertEqual(stat.S_IMODE(os.stat(self.permission_path).st_mode), 0o600)
        self.assertEqual(stat.S_IMODE(os.stat(os.path.dirname(self.permission_path)).st_mode), 0o700)
        self.assertNotIn("restore_token", self.start_options[0])
        rows += self.continuous_trial(self.stop_after_edge, remember=True)
        with open(self.permission_path) as source: second = json.load(source)["restore_token"]
        self.assertNotEqual(first, second)
        self.assertEqual(self.start_options[1]["restore_token"], first)
        self.assertEqual(self.start_options[1]["persist_mode"], 2)
        self.assertNotIn(first, json.dumps(rows) + self.stderr)
        self.assertNotIn(second, json.dumps(rows) + self.stderr)

    def test_v2_denial_consumes_token_without_retrying(self):
        self.version = 2
        self.continuous_trial(self.stop_after_edge, remember=True)
        rows = self.continuous_trial(self.stop_after_edge, "v2-denied", remember=True)
        self.assertFalse(os.path.exists(self.permission_path))
        self.assertEqual(self.start_count, 2)
        self.assertFalse(any(r["event"] in ("armed", "edge") for r in rows))
        self.assertFalse(self.process.get_successful())

    def test_v2_cancel_during_start_does_not_replay_consumed_approval(self):
        self.version = 2
        self.continuous_trial(self.stop_after_edge, remember=True)
        rows = self.continuous_trial(self.stop_after_edge, "v2-cancel-start", remember=True)
        self.assertFalse(os.path.exists(self.permission_path))
        self.assertEqual(self.start_count, 2)
        self.assertFalse(any(r["event"] in ("armed", "edge") for r in rows))
        self.assertFalse(self.process.get_successful())

    def test_v2_missing_persistence_grant_is_session_only(self):
        self.version = 2
        rows = self.continuous_trial(self.stop_after_edge, "v2-no-persistence", remember=True)
        self.assertEqual(sum(r["event"] == "edge" for r in rows), 1)
        self.assertFalse(os.path.exists(self.permission_path))

    def test_v2_invalid_response_never_enables_capture(self):
        for index, mode in enumerate(("v2-keyboard", "v2-clipboard", "v2-malformed-token", "v2-create-error")):
            with self.subTest(mode=mode):
                if index: self.tearDown(); self.setUp()
                self.version = 2
                rows = self.continuous_trial(self.stop_after_edge, mode, remember=True)
                self.assertFalse(any(r["event"] in ("armed", "edge") for r in rows))
                self.assertNotIn("ConnectToEIS", [name for name, args in self.calls])
                self.assertNotIn("CreateSession", [name for name, args in self.calls])
                self.assertFalse(os.path.exists(self.permission_path))

    def test_v2_request_error_does_not_disclose_consumed_token(self):
        self.version = 2
        self.continuous_trial(self.stop_after_edge, remember=True)
        with open(self.permission_path) as source: secret = json.load(source)["restore_token"]
        rows = self.continuous_trial(self.stop_after_edge, "v2-start-error", remember=True)
        self.assertNotIn(secret, json.dumps(rows) + self.stderr)
        self.assertFalse(os.path.exists(self.permission_path))
        self.assertEqual(self.start_count, 2)

    def test_v2_corrupt_saved_data_requests_normal_consent(self):
        self.version = 2
        os.makedirs(os.path.dirname(self.permission_path))
        with open(self.permission_path, "w") as target: target.write("not valid JSON")
        self.continuous_trial(self.stop_after_edge, remember=True)
        self.assertNotIn("restore_token", self.start_options[0])
        with open(self.permission_path) as source: self.assertTrue(json.load(source)["restore_token"])

    def test_v2_expired_token_can_be_replaced_by_normal_desktop_consent(self):
        self.version = 2
        os.makedirs(os.path.dirname(self.permission_path))
        with open(self.permission_path, "w") as target:
            json.dump({"version": 1, "restore_token": "offline-expired-token"}, target)
        rows = self.continuous_trial(self.stop_after_edge, remember=True)
        self.assertEqual(self.start_options[0]["restore_token"], "offline-expired-token")
        self.assertEqual(self.start_count, 1, "The portal, not the app, decides whether to prompt again")
        with open(self.permission_path) as source:
            self.assertNotEqual(json.load(source)["restore_token"], "offline-expired-token")
        self.assertNotIn("offline-expired-token", json.dumps(rows) + self.stderr)

    def test_v2_revocation_stops_without_restarting_or_switching(self):
        self.version = 2
        def handler(row):
            if row["event"] == "edge": self.signal(None, "Disabled", {})
        rows = self.continuous_trial(handler, remember=True)
        self.assertEqual(sum(row["event"] == "edge" for row in rows), 1)
        self.assertEqual(self.start_count, 1)
        self.assertEqual(self.enable_count, 1)
        self.assertFalse(self.process.get_successful())

    def test_v2_concurrent_helpers_cannot_consume_the_same_approval(self):
        self.version = 2
        others = []
        def handler(row):
            if row["event"] == "status" and "Requesting remembered pointer approval" in row.get("message", ""):
                others.append(self.spawn([BINARY, "--portal-edge-helper-continuous", "1", "remember"]))
            self.stop_after_edge(row)
        self.continuous_trial(handler, "v2-delay-start", remember=True)
        self.assertEqual(len(others), 1)
        others[0].wait(None)
        stdout = others[0].get_stdout_pipe().read_bytes(65536, None).get_data().decode()
        self.assertIn("Could not safely access saved portal permission", stdout)
        self.assertNotIn('"event":"armed"', stdout)
        self.assertEqual(self.start_count, 1)
        with open(self.permission_path) as source: self.assertTrue(json.load(source)["restore_token"])

    def test_v2_saved_credential_symlink_is_not_followed_or_replaced(self):
        self.version = 2
        os.makedirs(os.path.dirname(self.permission_path))
        unrelated = os.path.join(self.config.name, "unrelated-file")
        with open(unrelated, "w") as target: target.write("leave this alone")
        os.symlink(unrelated, self.permission_path)
        rows = self.continuous_trial(self.stop_after_edge, remember=True)
        self.assertFalse(any(r["event"] in ("armed", "edge") for r in rows))
        self.assertEqual(self.start_count, 0)
        self.assertTrue(os.path.islink(self.permission_path))
        with open(unrelated) as source: self.assertEqual(source.read(), "leave this alone")

    def test_multi_monitor_four_zones_horizontal_and_top(self):

        self.custom_zones = [
            (1200, 1920, 0, 541),
            (1440, 2560, 1200, 0),
            (3440, 1440, 2640, 541),
            (1440, 2560, 6080, 0),
        ]

        self.custom_activation = lambda barriers, _: (barriers[0]["barrier_id"], (7520., 1279.5))
        rows = self.trial(side=1)
        self.assertEqual([tuple(b["position"]) for b in self.installed_barriers], [(7520, 0, 7520, 2559)])
        edges = [r for r in rows if r["event"] == "edge"]
        self.assertEqual(edges, [{"event": "edge", "side": 1, "position": .5}], rows)
        self.assertTrue(self.process.get_successful())


        self.tearDown(); self.setUp()
        self.custom_zones = [
            (1200, 1920, 0, 541),
            (1440, 2560, 1200, 0),
            (3440, 1440, 2640, 541),
            (1440, 2560, 6080, 0),
        ]
        self.custom_activation = lambda barriers, _: (barriers[2]["barrier_id"], (2640. + 3439. / 2., 541.))
        events = []
        def handler(row):
            if row["event"] == "ready":
                self.command("CONFIG 3 2")
            elif row["event"] == "configured":
                self.assertEqual(len(self.installed_barriers), 4)
                self.assertEqual(
                    [tuple(b["position"]) for b in self.installed_barriers],
                    [(0, 541, 1199, 541), (1200, 0, 2639, 0), (2640, 541, 6079, 541), (6080, 0, 7519, 0)],
                )
                self.assertGreaterEqual(self.installed_barriers[2]["barrier_id"], 0x80000000)
                self.command("RESUME_GUARD")
            elif row["event"] == "guarded":
                release = [args for name, args in self.calls if name == "Release"][-1]
                self.assertEqual(tuple(release[1]["cursor_position"]), (2640. + 3439. / 2., 573.))
                events.append(("guarded", row["configuration"], row["barrierId"]))
                self.command("RESUME")
            elif row["event"] == "edge":
                events.append(("edge", row["side"], row["position"], row["configuration"], row["barrierId"]))
                self.command("CANCEL")
        rows = self.continuous_trial(handler, "multi-barriers", prepare=True)
        self.assertEqual(events, [("guarded", "3", 15), ("edge", 2, .5, "3", 15)], rows)

    def test_get_zones_after_eis_ready_still_installs_barriers(self):


        self.get_zones_delay_ms = 150
        ready = []
        def handler(row):
            if row["event"] == "ready":
                ready.append(True)
                self.command("CANCEL")
        rows = self.continuous_trial(handler, prepare=True)
        self.assertEqual(ready, [True], rows)


if __name__ == "__main__": unittest.main(verbosity=2)
