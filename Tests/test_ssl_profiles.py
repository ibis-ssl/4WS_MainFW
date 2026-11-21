"""SSL実試合プロファイルの読込と機体側の加速度・姿勢目標生成を検証する。"""

import math
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "Tool" / "simulation"))

from chassis_sim.core import Command, Config, Simulator  # noqa: E402
from chassis_sim.recorded_profiles import (  # noqa: E402
    RECORDED_PROFILE_DURATIONS,
    RECORDED_PROFILE_NAMES,
    recorded_profile_command,
    recorded_profile_initial_motion,
    recorded_profile_samples,
    recorded_profile_source_pose_samples,
)
from chassis_sim.scenarios import SCENARIOS, command_at  # noqa: E402
from compare_ssl_profiles import compare_profile  # noqa: E402


class VehicleReferenceControlTest(unittest.TestCase):
    def test_legacy_acceleration_cap_does_not_limit_motion(self):
        simulator = Simulator(Config.steer_reference())
        command = Command(vx=4.0, frame="world", acceleration_limit=3.0)
        simulator.step(command)
        self.assertGreater(simulator.target_vx, 3.0 * simulator.config.control_period)
        self.assertLessEqual(simulator.target_vx,
                             simulator.config.mu * 9.81 * simulator.config.control_period + 1e-6)

    def test_acceleration_transfers_load_and_preserves_balance(self):
        simulator = Simulator()
        for ax, ay in ((4.0, 0.0), (0.0, 4.0), (-3.0, 2.0)):
            loads = simulator._normal_loads(ax, ay)
            cfg = simulator.config
            self.assertTrue(all(n >= 0 for n in loads))
            self.assertAlmostEqual(sum(loads), cfg.mass * 9.81)
            self.assertAlmostEqual(sum(p[0] * n for p, n in zip(simulator.positions, loads)),
                                   -cfg.mass * cfg.cg_height * ax)
            self.assertAlmostEqual(sum(p[1] * n for p, n in zip(simulator.positions, loads)),
                                   -cfg.mass * cfg.cg_height * ay)
        loads = simulator._normal_loads(4.0, 0.0)
        self.assertGreater(loads[2] + loads[3], loads[0] + loads[1])

    def test_heading_target_generates_bounded_yaw_rate(self):
        config = Config(mu=2.0)
        simulator = Simulator(config)
        command = Command(target_yaw=math.pi / 2.0, angular_velocity_limit=10.0)
        simulator.step(command)
        first = simulator.target_omega
        self.assertGreater(first, 0.0)
        self.assertLessEqual(first, config.yaw_acceleration_limit * config.control_period + 1e-12)
        for _ in range(500):
            simulator.step(command)
        self.assertLessEqual(abs(simulator.target_omega), 10.0 + 1e-12)
        self.assertGreater(simulator.yaw, 0.0)

    def test_command_rejects_invalid_optional_limits(self):
        for kwargs in ({"target_yaw": math.nan}, {"acceleration_limit": 0.0},
                       {"angular_velocity_limit": -1.0}):
            with self.subTest(kwargs=kwargs), self.assertRaises(ValueError):
                Command(**kwargs)
        Command(angular_velocity_limit=0.0)


class RecordedProfileTest(unittest.TestCase):
    def test_all_manifest_profiles_are_available_as_scenarios(self):
        self.assertEqual(len(RECORDED_PROFILE_NAMES), 5)
        self.assertTrue(set(RECORDED_PROFILE_NAMES).issubset(SCENARIOS))

    def test_profiles_start_at_zero_and_have_monotonic_native_samples(self):
        for name in RECORDED_PROFILE_NAMES:
            with self.subTest(profile=name):
                rows = recorded_profile_samples(name)
                self.assertGreater(len(rows), 300)
                self.assertEqual(rows[0]["time_s"], 0.0)
                self.assertTrue(all(a["time_s"] < b["time_s"] for a, b in zip(rows, rows[1:])))
                self.assertLessEqual(rows[-1]["time_s"], RECORDED_PROFILE_DURATIONS[name] + 1e-9)

    def test_playback_uses_world_frame_and_holds_samples(self):
        for name in RECORDED_PROFILE_NAMES:
            with self.subTest(profile=name):
                rows = recorded_profile_samples(name)
                first = recorded_profile_command(name, 0.0)
                held = recorded_profile_command(name, rows[1]["time_s"] * 0.5)
                self.assertEqual(first, held)
                self.assertEqual(first.frame, "world")
                self.assertIsNotNone(first.target_yaw)
                self.assertIsNone(first.acceleration_limit)
                stopped = recorded_profile_command(name, RECORDED_PROFILE_DURATIONS[name])
                self.assertEqual((stopped.vx, stopped.vy), (0.0, 0.0))

    def test_each_recorded_scenario_runs_with_finite_commands(self):
        for name in RECORDED_PROFILE_NAMES:
            with self.subTest(profile=name):
                for time_s in (0.0, 0.5, RECORDED_PROFILE_DURATIONS[name] - 1e-6):
                    command = command_at(name, time_s)
                    self.assertTrue(all(math.isfinite(value) for value in
                                        (command.vx, command.vy, command.target_yaw)))

    def test_initial_motion_is_applied_consistently_to_body_and_wheels(self):
        motion = recorded_profile_initial_motion("ssl_direction_change_robot2")
        self.assertTrue(all(math.isfinite(value) for value in motion))
        simulator = Simulator()
        state = simulator.set_motion_state(*motion)
        self.assertAlmostEqual(state["vx"], motion[0])
        self.assertAlmostEqual(state["vy"], motion[1])
        self.assertAlmostEqual(state["omega"], motion[2])
        for wheel in state["wheels"]:
            point_vx = state["body_vx"] - motion[2] * wheel["y"]
            point_vy = state["body_vy"] + motion[2] * wheel["x"]
            self.assertAlmostEqual(abs(wheel["speed"]), math.hypot(point_vx, point_vy))

    def test_source_coordinates_are_available_for_each_logged_sample(self):
        source = recorded_profile_source_pose_samples("ssl_inplay_robot8")
        self.assertGreater(len(source), 300)
        self.assertAlmostEqual(source[0]["logged_source_x"], 1.7882730960845947)
        self.assertAlmostEqual(source[0]["logged_source_y"], -0.4029451310634613)
        self.assertAlmostEqual(source[0]["logged_source_yaw"], 2.7333438396453857)

    def test_logged_and_simulated_trajectory_can_be_compared(self):
        metrics, rows = compare_profile("ssl_high_speed_robot4", Config())
        self.assertGreater(len(rows), 300)
        self.assertEqual(rows[0]["time_s"], 0.0)
        self.assertAlmostEqual(rows[0]["logged_x"], 0.0)
        self.assertAlmostEqual(rows[0]["simulated_x"], 0.0)
        for value in metrics.values():
            if isinstance(value, float):
                self.assertTrue(math.isfinite(value))
        self.assertGreater(metrics["logged_path_length_m"], 0.0)
        self.assertGreater(metrics["simulated_path_length_m"], 0.0)


if __name__ == "__main__":
    unittest.main()
