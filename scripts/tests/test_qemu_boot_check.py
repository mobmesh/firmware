import sys
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import qemu_boot_check as qbc


class WaitForCliTestCase(unittest.TestCase):
    def test_sends_one_probe_for_the_remaining_timeout(self):
        console = mock.Mock()
        console.ask.return_value = "v1.17.1"

        with mock.patch.object(qbc.time, "time", return_value=10):
            reply = qbc.wait_for_cli(console, 40)

        self.assertEqual(reply, "v1.17.1")
        console.ask.assert_called_once_with("ver", timeout=30, quiet=True)


class PortTakenTestCase(unittest.TestCase):
    def test_a_listener_takes_the_port(self):
        with qbc.socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            listener.listen(1)
            self.assertTrue(qbc.port_taken(listener.getsockname()[1]))

    def test_a_free_port_is_not_taken(self):
        with qbc.socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        self.assertFalse(qbc.port_taken(port))

    def test_run_once_refuses_a_taken_port_without_launching(self):
        with mock.patch.object(qbc, "port_taken", return_value=True), \
             mock.patch.object(qbc.subprocess, "Popen") as popen:
            failures = qbc.run_once(["qemu"], {}, 0, Path("/nonexistent/uart0.log"))
        popen.assert_not_called()
        self.assertEqual(len(failures), 1)
        self.assertIn("already in use", failures[0])


class Nrf52CommandTestCase(unittest.TestCase):
    def test_cli_rides_serial_one(self):
        cmd = qbc.nrf52_command(Path("q"), "m", Path("a.bin"), Path("u.log"))
        serials = [cmd[i + 1] for i, arg in enumerate(cmd) if arg == "-serial"]
        self.assertEqual(serials[0], "file:u.log")
        self.assertIn("tcp:", serials[1])
        self.assertEqual(cmd[cmd.index("-kernel") + 1], "a.bin")


class SerialArgsTestCase(unittest.TestCase):
    def test_usb_console_is_serial_two(self):
        args = qbc.serial_args("usb", Path("u.log"))
        self.assertEqual(args[1], "file:u.log")
        self.assertIn("tcp:", args[5])

    def test_otg_console_is_serial_three(self):
        args = qbc.serial_args("otg", Path("u.log"))
        self.assertEqual(args[1], "file:u.log")
        self.assertIn("tcp:", args[7])

    def test_uart0_console_is_serial_zero_and_logged(self):
        args = qbc.serial_args("uart0", Path("u.log"))
        self.assertTrue(args[1].startswith("socket,id=uart0,"))
        self.assertIn("logfile=u.log", args[1])
        self.assertEqual(args[3], "chardev:uart0")


if __name__ == "__main__":
    unittest.main()


class UsbDescriptorRaceTestCase(unittest.TestCase):
    PANIC = "Guru Meditation Error: Core  1 panic'ed (IntegerDivideByZero). Exception was unhandled."

    def test_otg_divide_by_zero_is_the_race(self):
        self.assertTrue(qbc.usb_descriptor_race("otg", self.PANIC))

    def test_other_consoles_are_not_the_race(self):
        for console in ("usb", "uart0", None):
            self.assertFalse(qbc.usb_descriptor_race(console, self.PANIC))

    def test_other_otg_panics_are_not_the_race(self):
        self.assertFalse(qbc.usb_descriptor_race("otg", "Guru Meditation Error: Core  1 panic'ed (LoadProhibited)."))
        self.assertFalse(qbc.usb_descriptor_race("otg", ""))

    def test_race_budget_exceeds_the_normal_three(self):
        self.assertGreater(qbc.USB_RACE_ATTEMPTS, 3)
