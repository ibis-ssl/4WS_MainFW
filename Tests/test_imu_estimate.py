"""既知の剛体運動を与え、姿勢・重力・IMU位置補正の符号を検証する。"""

import math
import unittest

from main_rtt.imu_estimate import (CALIBRATION_SAMPLES, GRAVITY, LEVER_ARM, SAMPLE_PERIOD,
                                    Estimate, HorizontalLowPass, ImuEstimate, cross, sensor_to_body)


class ImuEstimateTests(unittest.TestCase):
    def test_horizontal_projection_ignores_vertical_motion_and_heading(self):
        pitch = math.radians(30)
        vertical = Estimate((0, 30, 110), (-math.sin(pitch), 0.0, math.cos(pitch)))
        self.assertLess(math.hypot(*vertical.horizontal_acceleration()), 1e-12)
        forward = Estimate((0, 30, 110), (math.cos(pitch), 2.0, math.sin(pitch)))
        self.assertEqual(forward.horizontal_acceleration(), (1.0, 2.0))

    def test_low_pass_retains_low_frequency_and_resets_on_gap(self):
        smoothing = HorizontalLowPass()
        steady = []
        for n in range(1000):
            t = n * SAMPLE_PERIOD
            output = smoothing.update((math.sin(math.tau * 2 * t), math.sin(math.tau * 50 * t)))
            if n >= 500:
                steady.append(output)
        slow, fast = (max(map(abs, axis)) for axis in zip(*steady))
        self.assertGreater(slow, .99)
        self.assertLess(fast, .05)
        self.assertIsNone(smoothing.update(None))
        self.assertEqual(smoothing.update((3.0, -2.0)), (3.0, -2.0))

    def calibrated(self, force=(0.0, 0.0, GRAVITY), bias=(.2, -.1, .4)):
        estimator = ImuEstimate(sensor_to_body(("+X", "+Y", "+Z")))
        for _ in range(CALIBRATION_SAMPLES):
            result = estimator.update(force, bias)
        self.assertIsNotNone(result)
        return estimator, result

    def test_static_tilt_and_bias(self):
        pitch = math.radians(18)
        force = (-(GRAVITY - .15) * math.sin(pitch), 0, (GRAVITY - .15) * math.cos(pitch))
        estimator, result = self.calibrated(force)
        self.assertAlmostEqual(result.attitude[1], 18.0)
        self.assertLess(math.hypot(*result.acceleration), 1e-10)
        estimator.invalidate("欠落")
        self.assertIsNone(estimator.update(force, (.2, -.1, .4)))
        estimator.recalibrate()
        self.assertIsNone(estimator.update(force, (.2, -.1, .4)))

    def test_yaw_rotation_and_sustained_linear_acceleration(self):
        estimator, _ = self.calibrated(bias=(0, 0, 0))
        omega = (0, 0, 8.0)
        radial = cross(omega, cross(omega, LEVER_ARM))
        force = (3 + radial[0], -1 + radial[1], GRAVITY)
        for _ in range(200):
            result = estimator.update(force, (0, 0, math.degrees(omega[2])))
        self.assertAlmostEqual(result.attitude[2], math.degrees(199.5 * 8 * SAMPLE_PERIOD))
        self.assertLess(math.dist(result.acceleration, (3.0, -1.0, 0.0)), 1e-6)

    def test_pitch_acceleration_corrects_vertical_offset(self):
        estimator, _ = self.calibrated(bias=(0, 0, 0))
        alpha = (0, 4.0, 0)
        tangent = cross(alpha, LEVER_ARM)
        for n in range(1, 151):
            time = n * SAMPLE_PERIOD
            pitch = .5 * alpha[1] * time**2
            omega = (0, alpha[1] * time, 0)
            radial = cross(omega, cross(omega, LEVER_ARM))
            up = (-GRAVITY * math.sin(pitch), 0.0, GRAVITY * math.cos(pitch))
            force = tuple(g + t + r for g, t, r in zip(up, tangent, radial))
            result = estimator.update(force, tuple(map(math.degrees, omega)))
        self.assertAlmostEqual(result.attitude[1], math.degrees(pitch))
        self.assertLess(math.hypot(*result.acceleration), 1e-7)

    def test_sensor_axis_mapping(self):
        basis = sensor_to_body(("-Y", "+X", "+Z"))
        estimator = ImuEstimate(basis)
        for _ in range(CALIBRATION_SAMPLES):
            estimator.update((0, 0, GRAVITY), (0, 0, 0))
        result = estimator.update((0, -2, GRAVITY), (0, 0, 0))
        self.assertEqual(result.acceleration, (2.0, 0.0, 0.0))
        with self.assertRaises(ValueError):
            sensor_to_body(("+X", "+Y", "-Z"))
        with self.assertRaises(ValueError):
            sensor_to_body(("+X", "-X", "+Z"))
