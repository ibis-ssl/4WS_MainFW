"""Tests for deterministic chassis target-speed profiles and their tracking response."""

import math
from pathlib import Path
import sys
import unittest


from chassis_sim.core import Command, Config, Simulator  # noqa: E402
from chassis_sim.profiles import (  # noqa: E402
    PROFILE_NAMES,
    profile_command,
    tracking_metrics,
)


PROFILE_DIRECTIONS = {
    "profile_forward": (1.0, 0.0),
    "profile_diagonal": (math.sqrt(0.5), math.sqrt(0.5)),
    "profile_lateral": (0.0, 1.0),
}


def expected_speed(t):
    if t < 0.5:
        return 0.0
    if t < 1.25:
        return 4.0 * (t - 0.5)
    if t < 2.25:
        return 3.0
    if t < 3.0:
        return 3.0 - 4.0 * (t - 2.25)
    if t < 3.5:
        return 0.0
    if t < 4.0:
        return -4.0 * (t - 3.5)
    if t < 4.75:
        return -2.0
    if t < 5.25:
        return -2.0 + 4.0 * (t - 4.75)
    return 0.0


def along_and_cross(state, direction):
    dx, dy = direction
    return (
        state["body_vx"] * dx + state["body_vy"] * dy,
        -state["body_vx"] * dy + state["body_vy"] * dx,
    )


class SpeedProfileCommandTest(unittest.TestCase):
    def test_profile_names_and_analytic_values(self):
        self.assertEqual(
            PROFILE_NAMES,
            ("profile_forward", "profile_diagonal", "profile_lateral"),
        )
        sample_times = (
            0.0, 0.25, 0.5, 0.75, 1.0, 1.25, 1.75, 2.25,
            2.5, 2.75, 3.0, 3.25, 3.5, 3.75, 4.0, 4.5,
            4.75, 5.0, 5.25, 6.0,
        )
        for name, direction in PROFILE_DIRECTIONS.items():
            for t in sample_times:
                with self.subTest(profile=name, time=t):
                    command = profile_command(name, t)
                    speed = expected_speed(t)
                    self.assertIsInstance(command, Command)
                    self.assertAlmostEqual(command.vx, speed * direction[0], places=12)
                    self.assertAlmostEqual(command.vy, speed * direction[1], places=12)
                    self.assertEqual(command.omega, 0.0)
                    self.assertEqual(command.frame, "body")

    def test_segment_boundaries_are_continuous(self):
        epsilon = 1.0e-9
        for name in PROFILE_NAMES:
            for boundary in (0.5, 1.25, 2.25, 3.0, 3.5, 4.0, 4.75, 5.25):
                before = profile_command(name, boundary - epsilon)
                at = profile_command(name, boundary)
                after = profile_command(name, boundary + epsilon)
                with self.subTest(profile=name, boundary=boundary):
                    self.assertLessEqual(math.hypot(before.vx - at.vx, before.vy - at.vy), 4.1e-9)
                    self.assertLessEqual(math.hypot(after.vx - at.vx, after.vy - at.vy), 4.1e-9)

    def test_commands_are_finite_and_depend_only_on_name_and_time(self):
        times = (0.0, 0.613, 1.891, 2.777, 3.812, 4.999, 20.0)
        first = {(name, t): profile_command(name, t) for name in PROFILE_NAMES for t in times}

        # Interleave later calls in reverse order to catch accidental mutable state.
        for name in reversed(PROFILE_NAMES):
            for t in reversed(times):
                command = profile_command(name, t)
                with self.subTest(profile=name, time=t):
                    self.assertEqual(command, first[(name, t)])
                    self.assertTrue(all(math.isfinite(value) for value in (
                        command.vx, command.vy, command.omega,
                    )))


class SpeedProfileTrackingTest(unittest.TestCase):
    def test_manual_straight_target_does_not_overshoot_command(self):
        simulator = Simulator(Config.steer_reference())
        command = Command(vx=3.0)
        maximum_target = -math.inf
        minimum_target = math.inf
        maximum_perpendicular_target = 0.0
        maximum_rotation_target = 0.0
        actual_lagged = False
        for _ in range(round(2.0 / simulator.config.dt)):
            state = simulator.step(command)
            maximum_target = max(maximum_target, state["target_vx"])
            minimum_target = min(minimum_target, state["target_vx"])
            maximum_perpendicular_target = max(
                maximum_perpendicular_target, abs(state["target_vy"]),
            )
            maximum_rotation_target = max(
                maximum_rotation_target, abs(state["target_omega"]),
            )
            actual_lagged |= state["target_vx"] - state["body_vx"] > 0.1
        self.assertTrue(actual_lagged)
        self.assertGreaterEqual(minimum_target, -1.0e-12)
        self.assertLessEqual(maximum_target, command.vx + 1.0e-12)
        self.assertLess(maximum_perpendicular_target, 1.0e-5)
        self.assertLess(maximum_rotation_target, 1.0e-5)

    def test_profiles_track_holds_and_settle_after_zero_command(self):
        for name, direction in PROFILE_DIRECTIONS.items():
            simulator = Simulator(Config.steer_reference())
            samples = {}
            snapshots = []
            sample_times = (2.2, 3.5, 4.7, 6.5)
            while simulator.time < sample_times[-1] - 1.0e-12:
                state = simulator.step(profile_command(name, simulator.time))
                if state["time"] <= 6.0 + 1.0e-12:
                    snapshots.append(state)
                for sample_time in sample_times:
                    if sample_time not in samples and state["time"] >= sample_time - 1.0e-12:
                        samples[sample_time] = state

            forward, forward_cross = along_and_cross(samples[2.2], direction)
            first_stop, first_stop_cross = along_and_cross(samples[3.5], direction)
            reverse, reverse_cross = along_and_cross(samples[4.7], direction)
            settled, settled_cross = along_and_cross(samples[6.5], direction)
            metrics = tracking_metrics(name, snapshots)
            with self.subTest(profile=name):
                self.assertTrue(metrics["tracking_passed"], metrics)
                self.assertLessEqual(metrics["velocity_rmse_m_s"], 0.10)
                self.assertLessEqual(metrics["maximum_velocity_error_m_s"], 0.25)
                self.assertLessEqual(metrics["plateau_overshoot_m_s"], 0.06)
                self.assertLessEqual(metrics["steady_state_max_error_m_s"], 0.03)
                self.assertLessEqual(metrics["stop_residual_max_m_s"], 0.03)
                self.assertAlmostEqual(forward, 3.0, delta=0.25)
                self.assertAlmostEqual(reverse, -2.0, delta=0.25)
                self.assertLess(abs(first_stop), 0.2)
                self.assertLess(abs(settled), 0.1)
                self.assertLess(max(
                    abs(forward_cross), abs(first_stop_cross),
                    abs(reverse_cross), abs(settled_cross),
                ), 0.02)
                self.assertLess(max(abs(samples[t]["omega"]) for t in sample_times), 0.02)

    def test_tracking_metrics_use_external_time_reference(self):
        reference = profile_command("profile_forward", 2.0)
        metrics = tracking_metrics("profile_forward", [{
            "time": 2.0,
            "body_vx": reference.vx,
            "body_vy": reference.vy,
            "target_vx": 0.0,
            "target_vy": 0.0,
        }])
        self.assertEqual(metrics["velocity_rmse_m_s"], 0.0)
        self.assertEqual(metrics["maximum_velocity_error_m_s"], 0.0)
        self.assertAlmostEqual(metrics["reference_generation_max_error_m_s"], 3.0)

    def test_tracking_metrics_reject_an_incomplete_run(self):
        snapshots = []
        for t in (0.0, 1.5, 2.0, 3.4, 4.5, 5.9):
            command = profile_command("profile_forward", t)
            snapshots.append({
                "time": t,
                "body_vx": command.vx,
                "body_vy": command.vy,
                "target_vx": command.vx,
                "target_vy": command.vy,
            })
        metrics = tracking_metrics("profile_forward", snapshots)
        self.assertEqual(metrics["velocity_rmse_m_s"], 0.0)
        self.assertFalse(metrics["tracking_passed"])


if __name__ == "__main__":
    unittest.main()
