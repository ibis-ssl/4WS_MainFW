"""RTT GUIの指令形式・送信スケジュールをローカルのTCP応答で確認する。"""

from dataclasses import replace
import math
from pathlib import Path
from queue import Empty
import socketserver
import struct
import sys
import tempfile
import threading
import time
import tkinter as tk
import unittest
from unittest.mock import MagicMock, Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Tool"))
from main_rtt.main_rtt_gui_transport import Command, RttClient, Transmission, limit_translation
from main_rtt.main_rtt_gui import Console
from main_rtt.dualsense import PadControl, Sample
from main_rtt.stlink import Probe, parse_probes


def word(packet, at):
    return struct.unpack_from(">H", packet, at)[0] - 32767


class DualSenseTests(unittest.TestCase):
    def test_dpad_cardinal_axes_precedence_and_neutral(self):
        pad = PadControl()

        def sample(value):
            return pad.update(value, can_drive=True, can_calibrate=False, now=0)

        sample(Sample())
        self.assertFalse(sample(Sample(r1=True, up=True)).enabled)
        sample(Sample())
        self.assertTrue(sample(Sample(r1=True)).enabled)
        for key, expected in (("up", (1, 0)), ("down", (-1, 0)), ("left", (0, 1)), ("right", (0, -1))):
            with self.subTest(key=key):
                result = sample(Sample(r1=True, left_x=-32768, right_x=-32768, **{key: True}))
                self.assertEqual((result.vx, result.vy, result.yaw), (*expected, 0.0))
        diagonal = sample(Sample(r1=True, up=True, right=True, left_x=-32768))
        self.assertEqual((diagonal.vx, diagonal.vy, diagonal.yaw), (0.0, 0.0, 0.0))
        self.assertEqual(sample(Sample(r1=True, down=True, l1=True)).vx, -.25)
        self.assertFalse(sample(Sample(up=True)).enabled)

    def test_signs_precision_and_required_neutral_rearm(self):
        pad = PadControl()

        def sample(value):
            return pad.update(value, can_drive=True, can_calibrate=False, now=0)

        self.assertFalse(sample(Sample(r1=True)).enabled)
        sample(Sample(left_x=1200))
        self.assertTrue(sample(Sample(r1=True)).enabled)
        result = sample(Sample(left_x=-32768, left_y=-32768, right_x=-32768, r1=True, l1=True))
        self.assertGreater(result.vx, 0)
        self.assertGreater(result.vy, 0)
        self.assertAlmostEqual(math.hypot(result.vx, result.vy), .25)
        self.assertEqual(result.yaw, .25)
        self.assertFalse(sample(Sample(cross=True, r1=True)).enabled)
        self.assertFalse(sample(Sample(r1=True)).enabled)
        sample(Sample())
        self.assertFalse(sample(Sample(right_y=32767, r1=True)).enabled)
        self.assertFalse(sample(Sample(r1=True)).enabled)
        sample(None)
        self.assertFalse(sample(Sample(r1=True)).enabled)

    def test_options_hold_and_triangle_only_at_neutral(self):
        pad = PadControl()

        def sample(value, now):
            return pad.update(value, can_drive=False, can_calibrate=True, now=now)

        sample(Sample(), 0)
        self.assertFalse(sample(Sample(triangle=True, left_x=32767), .1).toggle_frame)
        sample(Sample(), .2)
        self.assertTrue(sample(Sample(triangle=True), .3).toggle_frame)
        self.assertFalse(sample(Sample(options=True), 1).calibrate)
        self.assertTrue(sample(Sample(options=True), 2.02).calibrate)
        self.assertFalse(sample(Sample(options=True), 3.1).calibrate)


class PacketTests(unittest.TestCase):
    def test_polar_limits_and_header(self):
        packet = Command(speed=5, direction=-360, heading=270, kick=50, dribble=25).packet()
        self.assertEqual((len(packet), packet[0], packet[10], packet[11], packet[22], packet[23]), (64, 254, 10, 5, 9, 3))
        self.assertEqual((word(packet, 24), word(packet, 8)), (5000, -16384))
        self.assertAlmostEqual(word(packet, 26) / 1000, -math.tau, delta=.001)
        for command in (Command(speed=5.001), Command(speed=-.001), Command(direction=360.1)):
            with self.assertRaises(ValueError):
                command.packet()

    def test_axis_limits(self):
        packet = Command(mode=5, wheels=((5, 1800), (-5, -1800), (0, 0), (1, 90))).packet()
        self.assertEqual([word(packet, pos) for pos in (24, 26, 28, 30, 32, 34, 36)],
                         [5000, 32767, -5000, -32767, 0, 0, 1000])
        with self.assertRaises(ValueError):
            Command(mode=5, wheels=((-5.001, 0),) * 4).packet()

    def test_manual_cartesian_wire_format_and_limits(self):
        command = Command(mode=6, vx=-3, vy=4, omega=10, heading=90, world=True, use_heading=True,
                          vision=False, stop=True)
        packet = command.packet()
        self.assertEqual((packet[22], packet[23], packet[30]), (8, 6, 3))
        self.assertEqual(tuple(word(packet, offset) for offset in (24, 26, 28)), (-3000, 4000, 10000))
        self.assertEqual(struct.unpack_from(">H", packet, 38)[0], 100)
        self.assertEqual(struct.unpack_from(">H", packet, 40)[0], 5000)
        self.assertEqual(packet[42], 0)
        tuned = replace(command, manual_accel=2.5, manual_ff=False).packet()
        self.assertEqual(struct.unpack_from(">H", tuned, 40)[0], 2500)
        self.assertEqual(tuned[42], 1)
        max_accel = replace(command, manual_accel=20.0).packet()
        self.assertEqual(struct.unpack_from(">H", max_accel, 40)[0], 20000)
        packet_10 = replace(command, manual_limit=.01).packet()
        self.assertEqual(struct.unpack_from(">H", packet_10, 38)[0], 10)
        vx, vy = limit_translation(-3, 4, .10)
        self.assertAlmostEqual(vx, -.06)
        self.assertAlmostEqual(vy, .08)
        self.assertAlmostEqual(word(packet, 8) / 32767 * 180, 90, delta=.01)
        diagonal = Command(mode=6, vx=5 / math.sqrt(2), vy=5 / math.sqrt(2)).packet()
        self.assertLessEqual(math.hypot(word(diagonal, 24), word(diagonal, 26)), 5000)
        for invalid in (replace(command, vy=4.001), replace(command, omega=-10.001), replace(command, kick=5),
                        replace(command, manual_limit=.009), replace(command, manual_limit=5.01),
                        replace(command, manual_accel=.099), replace(command, manual_accel=20.001)):
            with self.assertRaises(ValueError):
                invalid.packet()


class ProbeTests(unittest.TestCase):
    def test_programmer_serial_and_board_names(self):
        output = """
        ST-Link Probe 0 :
           ST-LINK SN  : 1234abcd
           Board Name  : STLINK-V3MINIE
        ST-Link Probe 1 :
           ST-LINK SN  : 5678efab
           Board Name  : -
        """
        self.assertEqual(parse_probes(output), (Probe("1234ABCD", "STLINK-V3MINIE"), Probe("5678EFAB")))
        self.assertEqual(parse_probes("Error: No ST-LINK detected!"), ())

    def test_auto_connect_only_for_one_probe(self):
        gui = Console.__new__(Console)
        gui.probe_text = MagicMock()
        gui.probe_text.get.return_value = ""
        gui.probe_select, gui.status, gui.controls, gui.connect = (Mock() for _ in range(4))
        candidates = (Probe("1234ABCD"), Probe("5678EFAB"))
        gui.update_probes(candidates, None)
        gui.probe_select.configure.assert_called_with(values=tuple(p.label for p in candidates))
        gui.connect.assert_not_called()
        gui.update_probes((), None)
        gui.connect.assert_not_called()
        gui.update_probes(candidates[:1], None)
        gui.probe_text.set.assert_called_with(candidates[0].label)
        gui.connect.assert_called_once_with()


class ReconnectTests(unittest.TestCase):
    def create_root(self):
        try:
            root = tk.Tk()
        except tk.TclError as error:
            self.skipTest(str(error))
        root.withdraw()
        self.addCleanup(root.destroy)
        # 次のTk画面で前の接続先検索やポーリングが実行されないようにする。
        def cancel_pending():
            for job in root.tk.splitlist(root.tk.call("after", "info")):
                root.after_cancel(job)

        self.addCleanup(cancel_pending)
        return root

    def test_reconnect_drops_all_transmit_state(self):
        root = self.create_root()
        original, reconnect = Mock(), Mock()
        original.thread.is_alive.return_value = False
        reconnect.events.get_nowait.side_effect = Empty
        probe = Probe("1234ABCD")
        with (tempfile.TemporaryDirectory() as directory,
              patch("main_rtt.main_rtt_gui.ROOT", Path(directory)),
              patch("main_rtt.main_rtt_gui.DualSense", return_value=Mock(poll=Mock(return_value=None))),
              patch("main_rtt.main_rtt_gui.RttClient", side_effect=(original, reconnect))):
            gui = Console(root)
            gui.probes = {probe.label: probe}
            gui.probe_text.set(probe.label)
            gui.connect()
            gui.command_mode.set("6 · 機体の手動操作")
            gui.change_mode()
            gui.streaming = gui.buttons_active = True
            gui.manual_enable.set(True)
            gui.once = 7
            gui.disconnect(error=True)
            self.assertIsNotNone(gui.retry_due)
            gui.retry_due = 0.0
            gui.poll()
            self.assertIs(gui.client, reconnect)
            state = reconnect.update.call_args.args[0]
            self.assertFalse(state.streaming or state.buttons or state.once)
            self.assertEqual(state.packet[22] & 8, 8)
            self.assertFalse(gui.manual_enable.get())

    def test_dualsense_hotplug_stops_and_does_not_restore_gui_targets(self):
        root = self.create_root()
        device = Mock(poll=Mock(return_value=None))
        device.name = "DualSense Wireless Controller"
        with (tempfile.TemporaryDirectory() as directory,
              patch("main_rtt.main_rtt_gui.ROOT", Path(directory)),
              patch("main_rtt.main_rtt_gui.DualSense", return_value=device),
              patch.object(root, "focus_get", return_value=root)):
            gui = Console(root)
            client = gui.client = Mock()
            gui.online = gui.manual_limit_supported = True
            gui.mode = 2
            gui.manual_status = "READY"
            gui.streaming = True
            gui.manual_enable.set(True)
            gui.mouse_velocity(.08, .06)
            self.assertEqual(word(client.update.call_args.args[0].packet, 24), 80)

            def poll(value):
                device.poll.return_value = value
                gui.poll_gamepad()
                return client.update.call_args.args[0]

            stopped = poll(Sample(r1=True))
            self.assertTrue(gui.gamepad_active)
            self.assertEqual((gui.read("manual_limit"), gui.read("pad_max")), (3.0, 3.0))
            self.assertIn("接続中 · DualSense Wireless Controller", gui.gamepad_status.get())
            self.assertIn("R1 押", gui.gamepad_buttons.get())
            self.assertFalse(stopped.streaming or gui.manual_enable.get())
            self.assertEqual((stopped.once, stopped.packet[22] & 8), (1, 8))
            gui.set_stream(True)
            poll(Sample(r1=True))
            self.assertFalse(gui.manual_enable.get())
            poll(Sample())
            poll(Sample(r1=True))
            running = poll(Sample(left_x=-32768, r1=True))
            self.assertTrue(gui.manual_enable.get())
            self.assertEqual(word(running.packet, 26), 3000)
            self.assertIn("左 +100%", gui.gamepad_sticks.get())
            gui.sliders["pad_max"][0].set(2.0)
            running = poll(Sample(left_x=-32768, r1=True))
            self.assertEqual(word(running.packet, 26), 2000)
            self.assertEqual(struct.unpack_from(">H", running.packet, 38)[0], 3000)
            running = poll(Sample(up=True, r1=True, left_x=-32768, right_x=-32768))
            self.assertEqual(tuple(word(running.packet, at) for at in (24, 26, 28)), (2000, 0, 0))
            self.assertIn("十字 ↑", gui.gamepad_buttons.get())

            stopped = poll(None)
            self.assertFalse(gui.gamepad_active or stopped.streaming or gui.manual_enable.get())
            self.assertEqual(gui.gamepad_status.get(), "未接続")
            self.assertEqual(gui.gamepad_sticks.get(), "左 —\n右 —")
            self.assertIn("R1 —", gui.gamepad_buttons.get())
            self.assertEqual((stopped.once, stopped.packet[22] & 8), (2, 8))
            self.assertEqual((word(stopped.packet, 24), word(stopped.packet, 26)), (0, 0))
            self.assertEqual((gui.read("manual_limit"), gui.read("pad_max")), (.1, .1))
            poll(Sample())
            self.assertEqual((gui.read("manual_limit"), gui.read("pad_max")), (3.0, 2.0))
            gui.set_stream(True)
            poll(Sample())
            poll(Sample(r1=True))
            gui.gamepad_last_poll = time.monotonic() - .2
            stopped = poll(Sample(r1=True))
            self.assertTrue(gui.gamepad_active)
            self.assertFalse(stopped.streaming or gui.manual_enable.get())
            self.assertEqual((stopped.once, stopped.packet[22] & 8), (3, 8))


class FakeMain(socketserver.StreamRequestHandler):
    def handle(self):
        while True:
            try:
                data = self.rfile.readline()
            except OSError:
                return
            if not data:
                return
            line = data.decode().strip()
            self.server.received.append(line)
            if line == "input_status":
                reply = f"INPUT sw=3 src=NONE hz=0 cm4=0 buttons=0 key=00 cal={self.server.calibration}\n".encode()
            elif line == "init":
                self.server.calibration = "RUNNING"
                reply = b"OK init\n"
            elif line == "init_keep":
                reply = b"OK init_keep\n"
            elif line == "stop":
                self.server.calibration = "STOPPED"
                reply = b"OK stop\n"
            elif line.startswith("btn "):
                reply = b"OK btn\n"
            elif line.startswith("cmd "):
                reply = b"OK cmd\n"
            else:
                reply = b"REJECT line\n"
            try:
                self.wfile.write(reply)
            except OSError:
                return


class TransportTests(unittest.TestCase):
    def setUp(self):
        self.server = socketserver.ThreadingTCPServer(("127.0.0.1", 0), FakeMain)
        self.server.daemon_threads = True
        self.server.received = []
        self.server.calibration = "IDLE"
        self.thread = threading.Thread(target=self.server.serve_forever, kwargs={"poll_interval": .03}, daemon=True)
        self.thread.start()
        self.client = RttClient(*self.server.server_address)

    def tearDown(self):
        self.client.close()
        self.client.thread.join(1)
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(1)

    def received(self, prefix):
        return [line for line in self.server.received if line.startswith(prefix)]

    def wait(self, condition):
        deadline = time.monotonic() + 2
        while not condition():
            if time.monotonic() > deadline:
                self.fail(f"RTT条件が時間内に成立しませんでした: {self.server.received[-10:]}")
            time.sleep(.005)

    def test_live_stream_and_button_release(self):
        state = Transmission(Command().packet(), buttons=True, once=1, summary="initial")
        self.client.update(state)
        self.wait(lambda: self.received("btn 3 00"))
        state = replace(state, key=8)
        self.client.update(state)
        self.wait(lambda: self.received("btn 3 08") and self.received("cmd "))
        self.assertLess(self.server.received.index("btn 3 00"), self.server.received.index("btn 3 08"))
        state = replace(state, key=0, streaming=True, rate=50)
        self.client.update(state)
        self.wait(lambda: len(self.received("cmd ")) >= 4)
        state = replace(state, packet=Command(speed=5, direction=360).packet(), rate=200, summary="live")
        self.client.update(state)
        self.wait(lambda: word(bytes.fromhex(self.received("cmd ")[-1][4:]), 24) == 5000)
        self.client.update(replace(state, buttons=False, streaming=False))
        self.wait(lambda: self.received("btn off"))
        count = len(self.received("cmd "))
        time.sleep(.08)
        self.assertEqual(len(self.received("cmd ")), count)
        packets = [bytes.fromhex(line[4:]) for line in self.received("cmd ")]
        self.assertEqual([p[1] for p in packets], list(range(len(packets))))
        events = []
        while True:
            try:
                events.append(self.client.events.get_nowait())
            except Empty:
                break
        self.assertIn(("sent", "live"), events)

    def test_manual_stream_stops_when_gui_is_unresponsive(self):
        state = Transmission(Command(mode=6, vx=.2, stop=False).packet(), streaming=True)
        self.client.update(state)
        self.wait(lambda: len(self.received("cmd ")) >= 2)

        def expired():
            while not self.client.events.empty():
                if self.client.events.get_nowait()[0] == "manual_expired":
                    return True
            return False

        self.wait(expired)
        count = len(self.received("cmd "))
        self.client.gui_keepalive()
        time.sleep(.06)
        self.assertEqual(len(self.received("cmd ")), count)
        packet = Command(mode=6, stop=True).packet()
        self.client.update(replace(state, packet=packet))
        self.wait(lambda: len(self.received("cmd ")) > count)
        self.assertEqual(bytes.fromhex(self.received("cmd ")[-1][4:])[22] & 8, 8)

    def test_calibration_keepalive_and_cancel(self):
        self.client.update(Transmission(calibration=True))
        self.wait(lambda: self.received("init_keep"))
        self.assertEqual(self.server.received.count("init"), 1)
        self.client.update(Transmission())
        self.wait(lambda: self.server.calibration == "STOPPED")
        self.assertFalse(self.received("cmd "))


if __name__ == "__main__":
    unittest.main()
