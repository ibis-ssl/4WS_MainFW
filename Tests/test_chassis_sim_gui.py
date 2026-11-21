"""GUIの操作状態、描画、ログ再生を実Tkウィンドウで検証する。"""

import copy
import math
from pathlib import Path
import sys
import tempfile
import unittest


from chassis_sim.core import Command, Config, Simulator  # noqa: E402
from chassis_sim.gui import ChassisSimGUI  # noqa: E402
from chassis_sim.recording import Recorder  # noqa: E402


class GuiSmokeTest(unittest.TestCase):
    def setUp(self):
        try:
            import tkinter as tk

            self.root = tk.Tk()
        except Exception as error:
            self.skipTest(f"Tkウィンドウを作成できません: {error}")
        self.root.withdraw()
        self.gui = ChassisSimGUI(self.root, config=Config())

    def tearDown(self):
        if hasattr(self, "gui"):
            try:
                self.gui.close()
            except Exception:
                pass
        elif hasattr(self, "root"):
            self.root.destroy()

    def test_heading_input_and_stop_cancel_heading_control(self):
        self.gui.yaw_mode_var.set("姿勢角")
        self.gui._change_yaw_mode()
        self.gui.command_vars["omega"].set("90")
        command = self.gui._command()
        self.assertAlmostEqual(command.target_yaw, math.pi / 2)
        self.assertEqual(command.angular_velocity_limit, 10.0)
        self.gui.single_step()
        self.assertEqual(self.gui._last_snapshot["yaw_control"], 1.0)
        self.gui.stop_command()
        self.assertIsNone(self.gui._command().target_yaw)
        self.assertEqual(self.gui._command().omega, 0.0)

    def test_robot_force_components_sign_scale_and_zero(self):
        snapshot = copy.deepcopy(self.gui.simulator.snapshot())
        wheel = snapshot["wheels"][0]
        wheel.update(angle=math.pi / 2, drive_force=2.0, force_lat=3.0)
        renderer = self.gui.renderer
        renderer.draw_robot(snapshot)
        _, _, drive, lateral, _ = renderer.robot_wheels["FL"]
        def vector(arrow):
            start, end = arrow._posA_posB
            return end[0] - start[0], end[1] - start[1]
        scale = self.gui.config.contact_radius * .15
        self.assertAlmostEqual(vector(drive)[0], 0.0)
        self.assertAlmostEqual(vector(drive)[1], 2 * scale)
        self.assertAlmostEqual(vector(lateral)[0], -3 * scale)
        self.assertAlmostEqual(vector(lateral)[1], 0.0)
        snapshot["wheels"][1]["force_lat"] = 100.0
        wheel["drive_force"] = -1.0
        renderer.draw_robot(snapshot)
        self.assertAlmostEqual(vector(drive)[1], -scale)
        self.assertAlmostEqual(vector(lateral)[0], -3 * scale)
        wheel.update(drive_force=0.0, force_lat=0.0)
        renderer.draw_robot(snapshot)
        self.assertFalse(drive.get_visible())
        self.assertFalse(lateral.get_visible())

    def test_acceleration_components_and_fixed_world_scale(self):
        renderer = self.gui.renderer
        snapshot = copy.deepcopy(self.gui.simulator.snapshot())
        snapshot.update(vx=3.0, vy=4.0, ax=-2.0, ay=4.0, x=10.0, y=-8.0)
        renderer.draw_history([snapshot], "車体速度")
        data = {field: line.get_ydata() for line, field, _ in renderer._history_lines}
        self.assertAlmostEqual(data["accel_tangent"][0], 2.0)
        self.assertAlmostEqual(data["accel_normal"][0], 4.0)
        renderer.draw_world(snapshot, [-100, 100], [-100, 100])
        for limits in (self.gui.world_ax.get_xlim(), self.gui.world_ax.get_ylim()):
            self.assertAlmostEqual(limits[1] - limits[0], 3.0)
        snapshot.update(vx=0.0, vy=0.0)
        renderer.draw_history([snapshot], "車体速度")
        self.assertTrue(all(math.isnan(line.get_ydata()[0])
                            for line, field, _ in renderer._history_lines
                            if field.startswith("accel_")))
        renderer.draw_history([snapshot], "電流")
        self.assertEqual(len(self.gui.history_figure.axes), 1)

    def test_recorded_profile_overlays_logged_trajectory(self):
        renderer = self.gui.renderer
        self.gui.scenario_var.set("ssl_direction_change_robot2")
        renderer.draw_world(self.gui.simulator.snapshot(), [0.0], [0.0])
        self.assertTrue(renderer.world_recorded_trajectory.get_visible())
        self.assertGreater(len(renderer.world_recorded_trajectory.get_xdata()), 300)
        self.gui.scenario_var.set("forward")
        renderer.draw_world(self.gui.simulator.snapshot(), [0.0], [0.0])
        self.assertFalse(renderer.world_recorded_trajectory.get_visible())

    def test_center_acceleration_uses_contact_forces_and_body_frame(self):
        snap = copy.deepcopy(self.gui.simulator.snapshot())
        snap.update(yaw=math.pi / 2, ax=-4.0, ay=2.0)
        for wheel in snap["wheels"]:
            wheel.update(angle=0.0, force_long=1.0, force_lat=2.0,
                         drive_force=100.0)
        renderer = self.gui.renderer
        renderer.draw_robot(snap)
        scale = self.gui.config.contact_radius * .15
        for arrow, expected in (
            (renderer.robot_acceleration, (2.0, 4.0)),
            (renderer.robot_drive_acceleration, (2.0, 0.0)),
            (renderer.robot_lateral_acceleration, (0.0, 4.0)),
        ):
            start, end = arrow._posA_posB
            self.assertEqual(start, (0.0, 0.0))
            self.assertAlmostEqual(end[0], expected[0] * scale)
            self.assertAlmostEqual(end[1], expected[1] * scale)
        snap.update(ax=0.0, ay=0.0)
        for wheel in snap["wheels"]:
            wheel.update(force_long=0.0, force_lat=0.0)
        renderer.draw_robot(snap)
        self.assertFalse(renderer.robot_acceleration.get_visible())
        self.assertFalse(renderer.robot_drive_acceleration.get_visible())
        self.assertFalse(renderer.robot_lateral_acceleration.get_visible())

    def test_input_mode_pause_stop_command_and_reset(self):
        self.gui.command_vars["vx"].set("3")
        self.gui.command_vars["vy"].set("4")
        self.gui.input_mode_var.set("速さ・方向")
        self.gui._update_command_labels()
        self.assertAlmostEqual(float(self.gui.command_vars["vx"].get()), 5.0)
        self.assertAlmostEqual(float(self.gui.command_vars["vy"].get()), math.degrees(math.atan2(4, 3)))
        polar_command = self.gui._command()
        self.assertAlmostEqual(polar_command.vx, 3.0)
        self.assertAlmostEqual(polar_command.vy, 4.0)

        self.gui.running = True
        self.gui.pause()
        self.assertFalse(self.gui.running)
        self.assertAlmostEqual(self.gui._command().vx, 3.0)

        self.gui.scenario_var.set("forward")
        self.gui.stop_command()
        self.assertEqual(self.gui.scenario_var.get(), "manual")
        self.assertEqual(self.gui._command(), Command())

        self.gui.command_vars["vx"].set("1")
        self.gui.single_step()
        self.assertGreater(self.gui.simulator.time, 0.0)
        self.gui.reset()
        self.assertEqual(self.gui.simulator.time, 0.0)
        self.assertEqual(self.gui._command(), Command())

    def test_history_has_fixed_window_units_and_renders_all_choices(self):
        self.gui.command_vars["vx"].set("0.3")
        for _ in range(25):
            self.gui._advance_one()
        expected_units = {
            "車体速度": "並進速度 [m/s]",
            "車輪オドメトリ": "並進速度 [m/s]",
            "操舵角": "角度 [deg]",
            "駆動速度": "周速度 [m/s]",
            "電流": "電流 [A]",
            "機体姿勢": "機体姿勢 [deg]",
            "車輪の力": "力 [N]（実線:トルク/r 点線:接地縦力 破線:横力）",
        }
        for selection, unit in expected_units.items():
            with self.subTest(selection=selection):
                self.gui.history_var.set(selection)
                self.gui._draw()
                low, high = self.gui.history_ax.get_xlim()
                self.assertAlmostEqual(high - low, 10.0)
                self.assertEqual(self.gui.history_ax.get_ylabel(), unit)
        self.root.update_idletasks()

    def test_replay_never_steps_simulator_and_restart_returns_to_first_sample(self):
        with tempfile.TemporaryDirectory() as temporary_root:
            simulator = Simulator()
            recorder = Recorder(simulator.config, root=temporary_root, detailed=True)
            recorder.record(Command(), simulator.snapshot())
            for _ in range(8):
                command = Command(vx=0.2)
                recorder.record(command, simulator.step(command))
            directory = recorder.directory
            recorder.finish()

            live_time = self.gui.simulator.time
            self.gui.open_replay(directory)
            self.assertTrue(self.gui.replay_mode)
            self.gui.single_step()
            self.assertEqual(self.gui.simulator.time, live_time)

            last = len(self.gui.replay_snapshots) - 1
            self.gui.replay_index = last
            self.gui._last_snapshot = self.gui.replay_snapshots[last]
            self.gui._accumulator = 0.0001
            self.gui.start()
            self.assertEqual(self.gui.replay_index, 0)
            self.assertIs(self.gui._last_snapshot, self.gui.replay_snapshots[0])
            self.assertEqual(len(self.gui.history), 1)
            self.assertEqual(len(self.gui.trajectory_x), 1)
            self.gui._accumulator = 0.0001
            self.assertFalse(self.gui._advance_replay())
            self.assertEqual(self.gui.replay_index, 0)

            self.gui.exit_replay()
            self.assertFalse(self.gui.replay_mode)
            self.assertEqual(self.gui.simulator.time, 0.0)
            self.assertEqual(self.gui.replay_snapshots, [])
            self.assertEqual(str(self.gui.scenario_combo.cget("state")), "readonly")
            self.assertEqual(str(self.gui.command_entries[0].cget("state")), "normal")
            self.gui.command_vars["vx"].set("0.1")
            self.gui.single_step()
            self.assertEqual(self.gui.simulator.time, self.gui.config.dt)

    def test_model_invalid_stops_calculation(self):
        invalid = copy.deepcopy(self.gui.simulator.snapshot())
        invalid["status"] = "model_invalid"
        invalid["limits"] = ["支持範囲外"]
        self.gui.simulator.step = lambda _command: invalid
        self.gui.running = True
        self.gui._advance_one()
        self.assertFalse(self.gui.running)
        self.assertIn("モデル範囲外", self.gui.status_var.get())

    def test_mouse_updates_translation_in_both_input_modes_without_starting(self):
        self.gui.command_vars['omega'].set('1.25')
        self.gui._mouse_velocity(0.3, -0.4)
        self.assertAlmostEqual(self.gui._command().vx, 0.3)
        self.assertAlmostEqual(self.gui._command().vy, -0.4)
        self.assertEqual(self.gui._command().omega, 1.25)
        self.assertFalse(self.gui.running)
        self.gui.input_mode_var.set('速さ・方向')
        self.gui._update_command_labels()
        self.gui._mouse_velocity(-0.6, 0.8)
        self.assertAlmostEqual(self.gui._command().vx, -0.6, places=5)
        self.assertAlmostEqual(self.gui._command().vy, 0.8, places=5)
        self.gui._mouse_velocity(0, 0)
        self.assertEqual(self.gui._command(), Command(omega=1.25))

    def test_mouse_is_ignored_during_scenario_and_replay(self):
        self.gui.scenario_var.set('spin')
        self.gui._sync_command_state()
        self.gui._mouse_velocity(2, 1)
        self.assertEqual(self.gui._command(), Command())
        self.gui.scenario_var.set('manual')
        self.gui.replay_mode = True
        self.gui._sync_command_state()
        self.gui._mouse_velocity(2, 1)
        self.assertEqual(self.gui._command(), Command())

    def test_display_sampling_is_bounded_without_dropping_simulation_steps(self):
        state = self.gui.simulator.snapshot()
        for i in range(70001):
            snapshot = dict(state, time=i / 1000.0, x=i / 1000.0)
            self.gui._accept_snapshot(snapshot)
        self.assertEqual(self.gui._last_snapshot['time'], 70.0)
        self.assertLessEqual(len(self.gui.history), 1002)
        self.assertGreaterEqual(len(self.gui.history), 999)
        self.assertLessEqual(len(self.gui.trajectory_x), 6000)
        self.assertEqual(len(self.gui.trajectory_x), len(self.gui.trajectory_y))
        self.assertEqual(self.gui.history[-1]['time'], 70.0)

    def test_plot_artists_are_reused_across_frames_and_external_draws(self):
        self.gui._draw()
        axes = tuple(self.gui.history_figure.axes)
        history_lines = tuple(self.gui.history_ax.lines)
        robot_lines = tuple(self.gui.robot_ax.lines)
        self.gui._mouse_velocity(.2, .1)
        for _ in range(30):
            self.gui._advance_one()
        self.gui._draw()
        self.assertEqual(tuple(self.gui.history_figure.axes), axes)
        self.assertEqual(tuple(self.gui.history_ax.lines), history_lines)
        self.assertEqual(tuple(self.gui.robot_ax.lines), robot_lines)
        # A full canvas draw while paused must retain background caches, so the
        # next blit still includes artists after resizing/exposing the window.
        self.gui.canvas.draw()
        self.gui.history_canvas.draw()
        self.assertIsNotNone(self.gui.renderer._main_background)
        self.assertIsNotNone(self.gui.renderer._history_background)
        self.gui._draw()

    def test_close_cancels_pending_callbacks_and_is_idempotent(self):
        self.gui.canvas.draw_idle()
        self.gui.history_canvas.draw_idle()
        self.assertIsNotNone(self.gui._after_token)
        self.gui.close()
        self.assertTrue(self.gui._closed)
        self.assertIsNone(self.gui._after_token)
        self.assertIsNone(self.gui.canvas._idle_draw_id)
        self.assertIsNone(self.gui.history_canvas._idle_draw_id)
        self.gui.close()


if __name__ == "__main__":
    unittest.main()
