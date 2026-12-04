"""車輪計測専用RTTの分割受信と加速度推定を検証する。"""

import unittest

from main_rtt.wheel_plot import WHEEL_FRAME, WheelAcceleration, decode_wheel


class WheelPlotTests(unittest.TestCase):
    def test_wheel_frame_through_split_receive(self):
        packet = WHEEL_FRAME.pack(b"WHL1", 4101, 1, 1.0, -2.0, 3.0)
        buffer = bytearray(packet[:7])
        self.assertEqual(list(decode_wheel(buffer)), [])
        buffer.extend(packet[7:])
        self.assertEqual(list(decode_wheel(buffer)), [(4101, 1, 1.0, -2.0, 3.0)])

    def test_wheel_acceleration_adds_rotating_frame_term(self):
        motion = WheelAcceleration()
        self.assertIsNone(motion.update(0, 1, 2.0, 0.0, 3.0))
        self.assertEqual(motion.update(10, 1, 2.0, 0.0, 3.0), (0.0, 6.0))
        self.assertIsNone(motion.update(20, 0, 2.0, 0.0, 3.0))
        self.assertIsNone(motion.update(30, 1, 2.0, 0.0, 3.0))
        self.assertIsNone(motion.update(300, 1, 2.0, 0.0, 3.0))
