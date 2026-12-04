"""電源マウスのRTTフレームと、受信時刻を使った差分を検証する。"""

import unittest

from main_rtt.mouse_plot import MOUSE_FRAME, WHEEL_FRAME, MouseMotion, WheelAcceleration, decode_odometry


class MouseMotionTests(unittest.TestCase):
    def test_frame_keeps_signed_64_bit_counts_through_split_receive(self):
        encoded = MOUSE_FRAME.pack(b"MOU1", 2, -2**35, 2**40, 4100, 123, 0)
        buffer = bytearray(encoded[:13])
        self.assertEqual(list(decode_odometry(buffer)), [])
        buffer.extend(encoded[13:] + WHEEL_FRAME.pack(b"WHL1", 4101, 1, 1.0, -2.0, 3.0))
        self.assertEqual(list(decode_odometry(buffer)), [(b"MOU1", (2, -2**35, 2**40, 4100, 123, 0)),
                                                         (b"WHL1", (4101, 1, 1.0, -2.0, 3.0))])

    def test_wheel_acceleration_adds_rotating_frame_term(self):
        motion = WheelAcceleration()
        self.assertIsNone(motion.update(0, 1, 2.0, 0.0, 3.0))
        self.assertEqual(motion.update(10, 1, 2.0, 0.0, 3.0), (0.0, 6.0))
        self.assertIsNone(motion.update(20, 0, 2.0, 0.0, 3.0))
        self.assertIsNone(motion.update(30, 1, 2.0, 0.0, 3.0))
        self.assertIsNone(motion.update(300, 1, 2.0, 0.0, 3.0))

    def test_displacement_and_velocity_use_actual_interval_and_wrap(self):
        motion = MouseMotion(.1)
        self.assertEqual(motion.update(1000, 500, 0xfffffff5), (0.0, (0.0, 0.0), None, None))
        self.assertIsNone(motion.update(1050, 480, 0xfffffff5))
        _, position, velocity, _ = motion.update(1100, 450, 0xffffffff)
        self.assertEqual(position, (.01, -.005))
        self.assertEqual(velocity, (1.0, -.5))
        at, position, velocity, acceleration = motion.update(1250, 375, 14)
        self.assertAlmostEqual(at, .025)
        self.assertEqual(position, (.025, -.0125))
        for actual, expected in zip((*velocity, *acceleration), (1.0, -.5, 0.0, 0.0)):
            self.assertAlmostEqual(actual, expected)
        _, position, velocity, acceleration = motion.update(1350, 325, 250)
        self.assertAlmostEqual(position[0], .035)
        self.assertAlmostEqual(position[1], -.0175)
        self.assertIsNone(velocity)
        self.assertIsNone(acceleration)

    def test_filtered_acceleration_settles_for_constant_acceleration(self):
        motion = MouseMotion(.01)
        for step in range(80):
            t = step * .01
            x = round(.5 * 4.0 * t*t / .00001)
            _, _, _, accel = motion.update(x, -x, step * 10)
        self.assertAlmostEqual(accel[0], 4.0, places=3)
        self.assertAlmostEqual(accel[1], -4.0, places=3)
