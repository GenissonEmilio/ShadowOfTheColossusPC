"""The running game asks the desktop not to suspend, on private D-Bus buses."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

try:
    from gi.repository import Gio, GLib
except ImportError:
    Gio = GLib = None

ROOT = Path(__file__).resolve().parents[2]
SOURCES = ROOT / "PS2Recomp/ps2xRuntime/src/lib"
SERVICES = {
    "org.gnome.SessionManager": ("/org/gnome/SessionManager", "org.gnome.SessionManager", "susu", "u"),
    "org.freedesktop.ScreenSaver": ("/org/freedesktop/ScreenSaver", "org.freedesktop.ScreenSaver", "ss", "u"),
    "org.freedesktop.PowerManagement": ("/org/freedesktop/PowerManagement/Inhibit",
                                        "org.freedesktop.PowerManagement.Inhibit", "ss", "u"),
    "org.freedesktop.login1": ("/org/freedesktop/login1", "org.freedesktop.login1.Manager", "ssss", "h"),
}
LOGIND = "org.freedesktop.login1"
CONFIG = """<busconfig><listen>unix:tmpdir=/tmp</listen><auth>EXTERNAL</auth><policy context="default">
<allow send_destination="*" eavesdrop="true"/><allow eavesdrop="true"/><allow own="*"/></policy></busconfig>"""


@unittest.skipUnless(sys.platform.startswith("linux") and Gio and shutil.which("dbus-daemon")
                     and shutil.which("g++"), "needs PyGObject, dbus-daemon and g++")
class KeepAwakeTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.program = self.root / "keep-awake"
        subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror", f"-I{SOURCES}",
                        str(ROOT / "tests/native/desktop_keep_awake.cpp"), str(SOURCES / "desktop_keep_awake.cpp"),
                        "-o", str(self.program), "-pthread", "-ldl"], check=True)
        (self.root / "bus.conf").write_text(CONFIG)
        self.calls, self.gone, self.lock = {}, set(), None
        self.connections = []  # a collected connection would take its service down

    def bus(self):
        daemon = subprocess.Popen(["dbus-daemon", f"--config-file={self.root / 'bus.conf'}", "--nofork",
                                   "--print-address"], stdout=subprocess.PIPE, text=True)
        self.addCleanup(daemon.stdout.close)
        self.addCleanup(daemon.wait)
        self.addCleanup(daemon.terminate)
        address = daemon.stdout.readline().strip()
        flags = Gio.DBusConnectionFlags
        connection = Gio.DBusConnection.new_for_address_sync(
            address, flags.AUTHENTICATION_CLIENT | flags.MESSAGE_BUS_CONNECTION, None, None)
        connection.set_exit_on_close(False)
        self.connections.append(connection)
        return address, connection

    def serve(self, connection, service):
        path, interface, arguments, result = SERVICES[service]
        xml = (f'<node><interface name="{interface}"><method name="Inhibit">'
               + "".join(f'<arg type="{kind}" direction="in"/>' for kind in arguments)
               + f'<arg type="{result}" direction="out"/></method></interface></node>')

        def inhibit(connection, sender, path, interface, method, parameters, invocation):
            self.calls[service] = parameters.unpack()
            Gio.bus_watch_name_on_connection(connection, sender, Gio.BusNameWatcherFlags.NONE, None,
                                             lambda *_: self.gone.add(service))
            if service == LOGIND:
                self.lock, other = os.pipe()
                self.addCleanup(os.close, self.lock)
                files = Gio.UnixFDList.new()
                files.append(other)
                os.close(other)
                invocation.return_value_with_unix_fd_list(GLib.Variant("(h)", (0,)), files)
            else:
                invocation.return_value(GLib.Variant("(u)", (7,)))

        connection.register_object(path, Gio.DBusNodeInfo.new_for_xml(xml).interfaces[0], inhibit, None, None)
        connection.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
                             GLib.Variant("(su)", (service, 0)), None, Gio.DBusCallFlags.NONE, 5000, None)

    def until(self, condition):
        context = GLib.MainContext.default()
        deadline = GLib.get_monotonic_time() + 10_000_000
        while not condition():
            self.assertLess(GLib.get_monotonic_time(), deadline, "timed out")
            if not context.iteration(False):
                GLib.usleep(5000)

    def start(self, services):
        session_address, session = self.bus()
        system_address, system = self.bus()
        for service in services:
            self.serve(system if service == LOGIND else session, service)
        game = subprocess.Popen([str(self.program)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, text=True,
                                env={**os.environ, "DBUS_SESSION_BUS_ADDRESS": session_address,
                                     "DBUS_SYSTEM_BUS_ADDRESS": system_address})
        self.addCleanup(lambda: (game.kill(), game.communicate()))
        return game

    def lock_held(self):
        os.set_blocking(self.lock, False)
        try:
            return os.read(self.lock, 1) != b""
        except BlockingIOError:
            return True

    def test_every_service_is_asked_and_released(self):
        game = self.start(SERVICES)
        self.until(lambda: len(self.calls) == len(SERVICES))
        # 4 = suspend, 8 = idle.
        self.assertEqual(self.calls["org.gnome.SessionManager"][3], 12)
        self.assertEqual((self.calls[LOGIND][0], self.calls[LOGIND][3]), ("idle", "block"))
        self.assertEqual(game.stderr.readline().strip(), "[awake] session=1 screensaver=1 power=1 logind=1")
        for _ in range(20):
            GLib.MainContext.default().iteration(False)
            GLib.usleep(5000)
        self.assertEqual(self.gone - {LOGIND}, set())
        self.assertTrue(self.lock_held())
        game.stdin.write("stop\n")
        game.stdin.flush()
        self.assertEqual(game.stdout.readline().strip(), "released")
        self.until(lambda: self.gone == set(SERVICES))
        self.assertFalse(self.lock_held())
        self.assertIsNone(game.poll())

    def test_a_crash_releases_everything(self):
        game = self.start(SERVICES)
        self.until(lambda: len(self.calls) == len(SERVICES))
        game.stderr.readline()
        game.kill()
        self.until(lambda: self.gone == set(SERVICES))
        self.assertFalse(self.lock_held())

    def test_missing_services_do_not_stop_the_game(self):
        game = self.start(["org.gnome.SessionManager"])
        self.until(lambda: self.calls)
        self.assertEqual(game.stderr.readline().strip(), "[awake] session=1 screensaver=0 power=0 logind=0")
        game.communicate("stop\n", timeout=10)
        self.assertEqual(game.returncode, 0)


if __name__ == "__main__":
    unittest.main()
