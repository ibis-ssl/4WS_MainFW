"""機体シミュレーターの公開API、運動学、物理制約、決定性、数値収束を検証する。"""

import math
import importlib.util
from pathlib import Path
import sys
import tempfile
import unittest


from chassis_sim.core import (  # noqa: E402
    Command,
    Config,
    Simulator,
    inverse_kinematics,
    select_angle,
)


WHEEL_NAMES = ("FL", "FR", "RL", "RR")
SNAPSHOT_KEYS = {
    "time", "x", "y", "yaw", "vx", "vy", "omega", "body_vx", "body_vy",
    "ax", "ay", "alpha", "command_vx", "command_vy", "command_omega",
    "target_vx", "target_vy", "target_omega", "accel_scale", "status", "limits",
    "wheels", "target_yaw", "yaw_control", "odom_vx", "odom_vy", "odom_omega",
    "odom_x", "odom_y", "odom_yaw",
}
WHEEL_KEYS = {
    "name", "x", "y", "angle", "target_angle", "speed", "target_speed",
    "motor_rpm", "current", "ff_current", "torque", "drive_force", "normal_force", "force_long", "force_lat",
    "slip_long", "slip_lat", "friction_usage", "limits",
}


def run(command, duration, config=None):
    simulator = Simulator(config)
    snapshots = []
    for _ in range(round(duration / simulator.config.dt)):
        snapshots.append(simulator.step(command))
    return simulator, snapshots


class KinematicsTest(unittest.TestCase):
    def test_inverse_kinematics_matches_rigid_body_velocity(self):
        positions = ((0.4, 0.3), (0.4, -0.3), (-0.4, 0.3), (-0.4, -0.3))
        vx, vy, omega = 1.2, -0.35, 2.1
        wheels = inverse_kinematics(vx, vy, omega, positions)
        self.assertEqual(len(wheels), 4)
        for (x, y), (angle, speed) in zip(positions, wheels):
            # A rigid body's velocity at (x,y) is (vx-omega*y, vy+omega*x).
            expected_x = vx - omega * y
            expected_y = vy + omega * x
            self.assertAlmostEqual(speed * math.cos(angle), expected_x, places=12)
            self.assertAlmostEqual(speed * math.sin(angle), expected_y, places=12)

    def test_inverse_kinematics_pure_spin_has_expected_directions(self):
        a = 0.2
        positions = ((a, a), (a, -a), (-a, a), (-a, -a))
        wheels = inverse_kinematics(0.0, 0.0, 1.0, positions)
        for (x, y), (angle, speed) in zip(positions, wheels):
            self.assertAlmostEqual(speed * math.cos(angle), -y, places=12)
            self.assertAlmostEqual(speed * math.sin(angle), x, places=12)

    def test_zero_speed_holds_previous_target(self):
        previous = math.radians(233.0)
        angle, speed = select_angle(
            0.0, 0.0, current=-1.0, previous=previous,
            limit=math.radians(370.0), hysteresis=math.radians(5.0),
        )
        self.assertEqual(angle, previous)
        self.assertEqual(speed, 0.0)

    def test_angle_selection_reverses_drive_and_stays_inside_limit(self):
        limit = math.radians(370.0)
        angle, speed = select_angle(
            math.pi, 2.0, current=0.0, previous=0.0,
            limit=limit, hysteresis=math.radians(5.0),
        )
        self.assertAlmostEqual(angle, 0.0, places=12)
        self.assertAlmostEqual(speed, -2.0, places=12)
        self.assertLessEqual(abs(angle), limit)

        angle, speed = select_angle(
            math.radians(450.0), 1.0, current=math.radians(350.0),
            previous=math.radians(350.0), limit=limit,
            hysteresis=math.radians(5.0),
        )
        self.assertLessEqual(abs(angle), limit)
        self.assertAlmostEqual(angle, math.radians(270.0), places=12)
        self.assertAlmostEqual(speed, -1.0, places=12)

    def test_angle_branch_change_uses_hysteresis(self):
        limit = math.radians(370.0)
        kept_angle, kept_speed = select_angle(
            math.radians(91.0), 1.0, current=0.0, previous=math.radians(89.0),
            limit=limit, hysteresis=math.radians(5.0),
        )
        self.assertAlmostEqual(kept_angle, math.radians(91.0), places=12)
        self.assertGreater(kept_speed, 0.0)
        changed_angle, changed_speed = select_angle(
            math.radians(100.0), 1.0, current=0.0, previous=math.radians(89.0),
            limit=limit, hysteresis=math.radians(5.0),
        )
        self.assertAlmostEqual(changed_angle, math.radians(-80.0), places=12)
        self.assertLess(changed_speed, 0.0)


class ConfigurationTest(unittest.TestCase):
    def test_config_roundtrip_and_defaults(self):
        config = Config()
        config.validate()
        restored = Config.from_dict(config.to_dict())
        self.assertEqual(restored.to_dict(), config.to_dict())
        self.assertEqual(config.mass, 2.0)
        self.assertEqual(config.dt, 0.001)
        self.assertEqual(config.control_period, 0.002)
        self.assertEqual(config.drive_period, 0.002)
        self.assertEqual(config.current_limit, 5.0)
        self.assertEqual(config.mu, 0.8)
        self.assertEqual(config.contact_model, "friction")
        self.assertEqual(config.contact_positions(),
                         ((0.042, 0.052), (0.042, -0.052), (-0.050, 0.044), (-0.050, -0.044)))

    def test_config_rejects_unknown_nonfinite_and_nonpositive_values(self):
        with self.assertRaises(ValueError):
            Config.from_dict({**Config().to_dict(), "unknown_setting": 1})
        for key, value in (
            ("mass", 0.0),
            ("yaw_inertia", -1.0),
            ("wheel_radius", 0.0),
            ("current_limit", -0.1),
            ("dt", 0.0),
            ("contact_iterations", 0),
            ("mu", math.nan),
            ("voltage", math.inf),
        ):
            values = Config().to_dict()
            values[key] = value
            with self.subTest(key=key, value=value), self.assertRaises(ValueError):
                Config.from_dict(values)

    def test_invalid_center_of_gravity_is_rejected(self):
        # The CG must remain strictly inside the four-wheel support square.
        for key in ("cg_x", "cg_y"):
            values = Config().to_dict()
            values[key] = values["contact_radius"]
            with self.subTest(key=key), self.assertRaises(ValueError):
                Config.from_dict(values)

    def test_control_period_must_be_an_integer_number_of_steps(self):
        for dt, control_period in ((0.002, 0.001), (0.003, 0.01)):
            with self.subTest(dt=dt, control_period=control_period), self.assertRaises(ValueError):
                Config(dt=dt, control_period=control_period).validate()
        Config(dt=0.0005, control_period=0.01).validate()

    def test_command_frame_is_validated(self):
        Command(frame="body")
        Command(frame="world")
        with self.assertRaises(ValueError):
            Command(frame="invalid")


class SimulatorTest(unittest.TestCase):
    def test_main_wheel_odometry_recovers_signed_motion(self):
        simulator = Simulator()
        state = simulator.set_motion_state(-0.22, 0.37, 0.9)
        self.assertAlmostEqual(state["odom_vx"], -0.22)
        self.assertAlmostEqual(state["odom_vy"], 0.37)
        self.assertAlmostEqual(state["odom_omega"], 0.9)

    def test_main_current_updates_every_two_physics_steps(self):
        simulator = Simulator(Config(contact_model="no_slip", drive_controller="pi_ff", acceleration_ff=0.05))
        command = Command(vx=0.2)
        first, held, updated = (simulator.step(command)["wheels"][0] for _ in range(3))
        self.assertGreater(first["ff_current"], 0.13)
        self.assertEqual(first["current"], held["current"])
        self.assertNotEqual(held["current"], updated["current"])

    def test_fixed_heading_arc_has_lateral_acceleration_at_constant_speed(self):
        from chassis_sim.scenarios import command_at

        simulator = Simulator(Config(contact_model="no_slip"))
        for _ in range(3000):
            state = simulator.step(command_at("circle_fixed_yaw", simulator.time))
        self.assertAlmostEqual(state["yaw"], 0.0, places=2)
        self.assertAlmostEqual(math.hypot(state["vx"], state["vy"]), 0.7, places=2)
        self.assertGreater(math.hypot(state["ax"], state["ay"]), 0.3)
        self.assertAlmostEqual(state["odom_vx"], state["body_vx"], places=2)
        self.assertAlmostEqual(state["odom_vy"], state["body_vy"], places=2)

    def test_snapshot_contract_and_reset(self):
        simulator = Simulator()
        initial = simulator.snapshot()
        self.assertEqual(set(initial), SNAPSHOT_KEYS)
        self.assertEqual(tuple(wheel["name"] for wheel in initial["wheels"]), WHEEL_NAMES)
        self.assertTrue(all(set(wheel) == WHEEL_KEYS for wheel in initial["wheels"]))
        simulator.step(Command(vx=1.0))
        self.assertAlmostEqual(simulator.time, simulator.config.dt, places=15)
        simulator.reset()
        self.assertEqual(simulator.snapshot(), initial)

    def test_repeated_run_is_bitwise_deterministic(self):
        command = Command(vx=0.8, vy=-0.3, omega=1.1)
        first, first_history = run(command, 0.6)
        second, second_history = run(command, 0.6)
        self.assertEqual(first_history, second_history)
        self.assertEqual(first.snapshot(), second.snapshot())

    def test_straight_and_spin_move_in_commanded_direction(self):
        straight, _ = run(Command(vx=0.7), 1.5)
        state = straight.snapshot()
        self.assertGreater(state["x"], 0.25)
        self.assertGreater(state["body_vx"], 0.3)
        self.assertLess(abs(state["y"]), 0.03)
        self.assertLess(abs(state["yaw"]), 0.03)

        spin, _ = run(Command(omega=1.5), 1.5)
        state = spin.snapshot()
        self.assertGreater(state["yaw"], 0.4)
        self.assertGreater(state["omega"], 0.4)
        self.assertLess(math.hypot(state["x"], state["y"]), 0.05)

    def test_world_frame_direction_is_preserved_while_turning(self):
        simulator = Simulator()
        for _ in range(round(1.5 / simulator.config.dt)):
            simulator.step(Command(vx=0.5, omega=1.0, frame="world"))
        state = simulator.snapshot()
        self.assertGreater(state["x"], 0.15)
        self.assertLess(abs(state["y"]), 0.12)
        self.assertGreater(state["yaw"], 0.2)

    def test_all_reported_values_are_finite_and_constraints_hold(self):
        config = Config(contact_model="friction")
        _, history = run(Command(vx=2.0, vy=1.5, omega=8.0), 1.0, config)
        scalar_keys = SNAPSHOT_KEYS - {"status", "limits", "wheels"}
        for state in history:
            self.assertEqual(state["status"], "running")
            for key in scalar_keys:
                self.assertTrue(math.isfinite(state[key]), (key, state[key]))
            self.assertGreaterEqual(state["accel_scale"], 0.0)
            self.assertLessEqual(state["accel_scale"], 1.0)
            total_normal_force = 0.0
            for wheel in state["wheels"]:
                for key in WHEEL_KEYS - {"name", "limits"}:
                    self.assertTrue(math.isfinite(wheel[key]), (wheel["name"], key, wheel[key]))
                self.assertGreaterEqual(wheel["normal_force"], -1e-10)
                self.assertGreaterEqual(wheel["friction_usage"], -1e-10)
                self.assertLessEqual(wheel["friction_usage"], 1.0 + 1e-8)
                self.assertLessEqual(abs(wheel["current"]), config.current_limit + 1e-10)
                self.assertLessEqual(abs(wheel["angle"]), math.radians(config.steering_limit_deg) + 1e-10)
                total_normal_force += wheel["normal_force"]
            self.assertAlmostEqual(total_normal_force, config.mass * 9.81, delta=2e-8)

    def test_center_of_gravity_load_transfer_has_correct_sign(self):
        config = Config(cg_x=0.015, cg_y=-0.01)
        simulator = Simulator(config)
        loads = {wheel["name"]: wheel["normal_force"] for wheel in simulator.snapshot()["wheels"]}
        self.assertGreater(loads["FL"] + loads["FR"], loads["RL"] + loads["RR"])
        self.assertGreater(loads["FR"] + loads["RR"], loads["FL"] + loads["RL"])
        self.assertAlmostEqual(sum(loads.values()), config.mass * 9.81, delta=1e-10)

    def test_short_steering_time_constant_does_not_overshoot_target(self):
        simulator = Simulator(Config(steering_tau=1e-6))
        targets = (0.01, -0.01, 0.02, -0.02)
        for wheel, target in zip(simulator._wheels, targets):
            wheel["target_angle"] = target
            wheel["target_speed"] = 0.0
        simulator._update_steering_and_drive()
        for wheel, target in zip(simulator._wheels, targets):
            with self.subTest(target=target):
                self.assertLessEqual(abs(wheel["angle"]), abs(target))
                self.assertAlmostEqual(wheel["angle"], target, places=12)

    def test_reported_contact_forces_match_rigid_body_acceleration(self):
        config = Config(cg_x=0.008, cg_y=-0.006)
        simulator = Simulator(config)
        command = Command(vx=0.9, vy=0.35, omega=2.0)
        for step in range(300):
            yaw_before = simulator.yaw
            state = simulator.step(command)
            force_x_body = force_y_body = moment = 0.0
            for wheel in state["wheels"]:
                c, s = math.cos(wheel["angle"]), math.sin(wheel["angle"])
                force_x = wheel["force_long"] * c - wheel["force_lat"] * s
                force_y = wheel["force_long"] * s + wheel["force_lat"] * c
                force_x_body += force_x
                force_y_body += force_y
                rx, ry = wheel["x"] - config.cg_x, wheel["y"] - config.cg_y
                moment += rx * force_y - ry * force_x

            c, s = math.cos(yaw_before), math.sin(yaw_before)
            force_x_world = c * force_x_body - s * force_y_body
            force_y_world = s * force_x_body + c * force_y_body
            with self.subTest(step=step):
                self.assertAlmostEqual(force_x_world, config.mass * state["ax"], delta=2e-9)
                self.assertAlmostEqual(force_y_world, config.mass * state["ay"], delta=2e-9)
                self.assertAlmostEqual(moment, config.yaw_inertia * state["alpha"], delta=2e-9)

    def test_acceleration_is_infeasible_when_loaded_contacts_cannot_make_moment(self):
        config = Config.steer_reference(mu=100.0, current_limit=100.0, motor_kt=1.0)
        simulator = Simulator(config)
        support_half_width = config.contact_radius / math.sqrt(2.0)
        edge_acceleration = 9.81 * support_half_width / config.cg_height
        acceleration = (edge_acceleration, edge_acceleration, 100.0)
        trial_velocity = tuple(value * config.control_period for value in acceleration)
        angles = [angle for angle, _ in inverse_kinematics(
            *trial_velocity, simulator._lever_positions,
        )]

        # At this load-transfer corner only one wheel carries load. A single contact
        # supplies two force components and cannot independently satisfy Fx, Fy, Mz.
        loads = simulator._normal_loads(acceleration[0], acceleration[1])
        self.assertEqual(sum(load > 1e-9 for load in loads), 1)
        self.assertFalse(simulator._scale_is_feasible(1.0, acceleration, angles))

    def test_unpowered_contact_never_adds_kinetic_energy(self):
        config = Config(contact_iterations=12)
        cases = (
            # Translating and rotating body on stationary, diagonally steered wheels.
            ((1.2, -0.4), 0.8, (0.0, 0.0, 0.0, 0.0), (45.0, -30.0, 120.0, -100.0)),
            # Counter-rotating wheels transfer energy through differently oriented contacts.
            ((0.0, 0.0), 0.0, (100.0, -80.0, 60.0, -40.0), (45.0, -45.0, 135.0, -135.0)),
            # Combined body and wheel motion exercises longitudinal and lateral impulses.
            ((-0.7, 0.5), -1.4, (20.0, 70.0, -50.0, 10.0), (15.0, 75.0, -110.0, 160.0)),
        )

        def energy(simulator, body_velocity):
            result = 0.5 * config.mass * sum(value * value for value in body_velocity)
            result += 0.5 * config.yaw_inertia * simulator.omega**2
            result += sum(0.5 * config.wheel_inertia * wheel["omega"]**2
                          for wheel in simulator._wheels)
            return result

        for body_velocity, body_omega, wheel_omegas, angles_deg in cases:
            simulator = Simulator(config)
            simulator.omega = body_omega
            for wheel, wheel_omega, angle_deg in zip(
                    simulator._wheels, wheel_omegas, angles_deg):
                wheel["angle"] = math.radians(angle_deg)
                wheel["omega"] = wheel_omega
                wheel["current"] = wheel["torque"] = 0.0
            before = energy(simulator, body_velocity)
            final_velocity = simulator._solve_contacts(*body_velocity)
            after = energy(simulator, final_velocity)
            with self.subTest(body_velocity=body_velocity, body_omega=body_omega):
                self.assertLess(after, before)
                self.assertLessEqual(after, before + 2e-12)

    def test_world_frame_hold_requests_zero_physical_acceleration(self):
        simulator = Simulator()
        simulator.yaw = 0.7
        simulator.vx, simulator.vy, simulator.omega = 0.8, -0.3, 1.2
        body_vx, body_vy = simulator._body_from_world(
            simulator.vx, simulator.vy, simulator.yaw,
        )
        simulator.target_vx, simulator.target_vy = body_vx, body_vy
        simulator.target_omega = simulator.omega
        simulator.command = Command(
            vx=simulator.vx, vy=simulator.vy, omega=simulator.omega, frame="world",
        )

        simulator._control_update()

        # Constant world velocity has zero physical acceleration. Its body-coordinate
        # components still rotate at (omega*vy, -omega*vx), integrated for one period.
        period = simulator.config.control_period
        self.assertAlmostEqual(simulator.target_vx, body_vx + simulator.omega * body_vy * period)
        self.assertAlmostEqual(simulator.target_vy, body_vy - simulator.omega * body_vx * period)
        self.assertAlmostEqual(simulator.target_omega, simulator.omega)
        self.assertEqual(simulator.accel_scale, 1.0)
        self.assertNotIn("加速度制限", simulator.limits)

    def test_halving_timestep_converges_to_same_motion(self):
        command = Command(vx=0.55, vy=0.2, omega=0.8)
        coarse, _ = run(command, 1.2, Config(dt=0.001))
        fine, _ = run(command, 1.2, Config(dt=0.0005))
        a, b = coarse.snapshot(), fine.snapshot()
        # Semi-implicit Euler is first order. At 0.5--1 ms, these bounds allow
        # accumulated O(dt) error while still detecting a timestep-dependent model.
        self.assertLess(math.hypot(a["x"] - b["x"], a["y"] - b["y"]), 0.015)
        self.assertLess(abs(a["yaw"] - b["yaw"]), 0.015)
        self.assertLess(math.hypot(a["vx"] - b["vx"], a["vy"] - b["vy"]), 0.04)
        self.assertLess(abs(a["omega"] - b["omega"]), 0.04)


class RecordingTest(unittest.TestCase):
    def test_detailed_recording_roundtrips_final_snapshot(self):
        from chassis_sim.recording import Recorder, load_replay

        config = Config()
        simulator = Simulator(config)
        command = Command(vx=0.2, omega=0.3)
        with tempfile.TemporaryDirectory() as temporary_root:
            recorder = Recorder(config, scenario="combined", root=temporary_root, detailed=True)
            snapshots = []
            for _ in range(25):
                state = simulator.step(command)
                snapshots.append(state)
                recorder.record(command, state)
            result = recorder.finish()
            replay_config, replay = load_replay(recorder.directory)

            self.assertTrue((recorder.directory / "config.json").is_file())
            self.assertTrue((recorder.directory / "commands.jsonl").is_file())
            self.assertTrue((recorder.directory / "telemetry.csv").is_file())
            self.assertTrue((recorder.directory / "result.json").is_file())
            self.assertEqual(replay_config["mass"], config.mass)
            self.assertEqual(len(replay), len(snapshots))
            self.assertAlmostEqual(replay[-1]["time"], snapshots[-1]["time"])
            self.assertEqual(tuple(wheel["name"] for wheel in replay[-1]["wheels"]), WHEEL_NAMES)
            self.assertIsInstance(result, dict)

    def test_headless_entrypoint_produces_replayable_log(self):
        from chassis_sim.recording import load_replay

        entrypoint = Path(__file__).resolve().parents[1] / "Tool" / "simulation" / "chassis_sim.py"
        spec = importlib.util.spec_from_file_location("chassis_sim_entrypoint", entrypoint)
        self.assertIsNotNone(spec)
        self.assertIsNotNone(spec.loader)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)

        config = Config()
        with tempfile.TemporaryDirectory() as temporary_root:
            directory, result = module.run_headless(
                config, "idle", 0.012, log_root=temporary_root, detailed=False,
            )
            replay_config, replay = load_replay(directory)
            self.assertEqual(result["completion"], "completed")
            self.assertTrue(result["constraints_passed"])
            self.assertEqual(result["constraint_violations"], {})
            self.assertEqual(replay_config, config.to_dict())
            self.assertAlmostEqual(replay[0]["time"], 0.0)
            self.assertAlmostEqual(replay[-1]["time"], 0.012, places=12)
            self.assertEqual(tuple(wheel["name"] for wheel in replay[-1]["wheels"]), WHEEL_NAMES)

    def test_same_time_terminal_state_replaces_running_replay_tail(self):
        from chassis_sim.recording import load_replay

        entrypoint = Path(__file__).resolve().parents[1] / "Tool" / "simulation" / "chassis_sim.py"
        spec = importlib.util.spec_from_file_location("chassis_sim_invalid_entrypoint", entrypoint)
        self.assertIsNotNone(spec)
        self.assertIsNotNone(spec.loader)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)

        # At t=0.2 lateral steering becomes impossible with this narrow range.
        # The invalid snapshot shares its timestamp with the preceding running state;
        # replay must retain the terminal state without introducing duplicate times.
        config = Config(steering_limit_deg=10.0)
        with tempfile.TemporaryDirectory() as temporary_root:
            directory, result = module.run_headless(
                config, "lateral", 0.3, log_root=temporary_root, detailed=True,
            )
            _, replay = load_replay(directory)
            self.assertEqual(result["completion"], "model_invalid")
            self.assertEqual(replay[-1]["status"], "model_invalid")
            self.assertAlmostEqual(replay[-1]["time"], result["simulated_seconds"])
            self.assertTrue(all(a["time"] < b["time"] for a, b in zip(replay, replay[1:])))


if __name__ == "__main__":
    unittest.main()
