"""機体シミュレーターの操作、可視化、設定編集、ログ再生を担うGUI。"""

from __future__ import annotations

import json
import math
import time
from collections import deque
from pathlib import Path
from typing import Any, Callable

from .core import Command, Config, Simulator
from .recording import Recorder, load_replay
from .scenarios import SCENARIOS, command_at
from .mouse_pad import VelocityPad


WHEEL_ORDER = ("FL", "FR", "RL", "RR")
MAIN_WHEEL_IDS = {"FL": "G3", "FR": "G0", "RL": "G2", "RR": "G1"}
ASSUMED_PARAMETERS = {
    "yaw_inertia",
    "motor_kt",
    "drive_efficiency",
    "motor_no_load_rpm_24v",
    "wheel_inertia",
    "steering_tau",
    "velocity_response",
    "wheel_kp",
    "wheel_ki",
    "cg_x",
    "cg_y",
    "mu",
    "voltage",
    "acceleration_limit",
    "acceleration_ff",
    "steering_limit_deg",
    "steering_motor_rpm",
    "steering_counts_per_turn",
}
HISTORY_OPTIONS = {
    "車体速度": ("body_vx", "body_vy", "omega"),
    "車輪オドメトリ": ("odom_vx", "odom_vy", "odom_omega"),
    "操舵角": ("angle", "target_angle"),
    "駆動速度": ("speed", "target_speed"),
    "電流": ("current", "ff_current"),
    "機体姿勢": ("yaw", "target_yaw"),
    "車輪の力": ("drive_force", "force_long", "force_lat"),
}


class ChassisSimGUI:
    """Tkのイベントループ上でシミュレーションとリプレイを表示する。"""

    def __init__(self, root: Any, replay: str | Path | None = None,
                 config: Config | None = None) -> None:
        import tkinter as tk
        from tkinter import ttk

        from matplotlib.backends.backend_tkagg import FigureCanvasTkAgg
        from matplotlib.figure import Figure
        from matplotlib import rcParams

        rcParams["font.family"] = ["Yu Gothic", "Meiryo", "DejaVu Sans"]

        self.tk = tk
        self.ttk = ttk
        self.root = root
        self.root.title("4輪ステア機体シミュレーター")
        self.root.geometry("1460x900")
        self.root.minsize(1100, 700)

        self.config = config if config is not None else Config()
        self.simulator = Simulator(self.config)
        self.running = False
        self.replay_mode = False
        self.replay_snapshots: list[dict[str, Any]] = []
        self.replay_index = 0
        self.recorder: Recorder | None = None
        self.history: deque[dict[str, Any]] = deque(maxlen=1002)
        self.trajectory_x: deque[float] = deque(maxlen=6000)
        self.trajectory_y: deque[float] = deque(maxlen=6000)
        self._next_scene_wall = self._next_chart_wall = self._next_table_wall = 0.0
        self._last_wall = time.perf_counter()
        self._accumulator = 0.0
        self._closed = False
        self._after_token: str | None = None
        self._last_snapshot = self.simulator.snapshot()

        self.command_vars = {
            "vx": tk.StringVar(value="0.0"),
            "vy": tk.StringVar(value="0.0"),
            "omega": tk.StringVar(value="0.0"),
        }
        self.yaw_mode_var = tk.StringVar(value="角速度")
        self.frame_var = tk.StringVar(value="body")
        self.input_mode_var = tk.StringVar(value="成分 (vx, vy)")
        self._last_input_mode = self.input_mode_var.get()
        self.scenario_var = tk.StringVar(value="manual")
        self.speed_var = tk.StringVar(value="1")
        self.history_var = tk.StringVar(value="車体速度")
        self.detailed_var = tk.BooleanVar(value=False)
        self.status_var = tk.StringVar(value="停止中")
        self.limits_var = tk.StringVar(value="制限: なし")
        self.mouse_max_speed_var = tk.StringVar(value="1.0")

        outer = ttk.Panedwindow(root, orient=tk.HORIZONTAL)
        outer.pack(fill=tk.BOTH, expand=True)
        controls_container = ttk.Frame(outer)
        controls_canvas = tk.Canvas(controls_container, width=250, highlightthickness=0)
        controls_scroll = ttk.Scrollbar(controls_container, orient="vertical", command=controls_canvas.yview)
        controls_canvas.configure(yscrollcommand=controls_scroll.set)
        controls_scroll.pack(side=tk.RIGHT, fill=tk.Y)
        controls_canvas.pack(side=tk.LEFT, fill=tk.BOTH, expand=True)
        self.controls = ttk.Frame(controls_canvas, padding=8)
        controls_window = controls_canvas.create_window((0, 0), window=self.controls, anchor="nw")
        self.controls.bind('<Configure>', lambda _event: controls_canvas.configure(
            scrollregion=controls_canvas.bbox('all')))
        controls_canvas.bind('<Configure>', lambda event: controls_canvas.itemconfigure(
            controls_window, width=event.width))
        center = ttk.Frame(outer, padding=4)
        right = ttk.Frame(outer, padding=4)
        outer.add(controls_container, weight=0)
        outer.add(center, weight=3)
        outer.add(right, weight=2)
        self._build_controls()

        self.figure = Figure(figsize=(7.2, 7.8), dpi=100, constrained_layout=True)
        self.world_ax = self.figure.add_subplot(211)
        self.robot_ax = self.figure.add_subplot(212)
        self.canvas = FigureCanvasTkAgg(self.figure, master=center)
        self.canvas.get_tk_widget().pack(fill=tk.BOTH, expand=True)

        self.history_figure = Figure(figsize=(5.2, 4.1), dpi=100, constrained_layout=True)
        self.history_ax = self.history_figure.add_subplot(111)
        selector = ttk.Frame(right)
        selector.pack(fill=tk.X)
        ttk.Label(selector, text="直近10秒").pack(side=tk.LEFT)
        history_combo = ttk.Combobox(
            selector, textvariable=self.history_var,
            values=tuple(HISTORY_OPTIONS), state="readonly", width=12,
        )
        history_combo.pack(side=tk.RIGHT)
        history_combo.bind("<<ComboboxSelected>>", lambda _event: self._draw())
        self.history_canvas = FigureCanvasTkAgg(self.history_figure, master=right)
        self.history_canvas.get_tk_widget().pack(fill=tk.BOTH, expand=True)
        self._build_wheel_table(right)

        footer = ttk.Frame(root, padding=(8, 3))
        footer.pack(fill=tk.X)
        ttk.Label(footer, textvariable=self.status_var).pack(side=tk.LEFT)
        ttk.Label(footer, textvariable=self.limits_var).pack(side=tk.RIGHT)

        self.root.protocol("WM_DELETE_WINDOW", self.close)
        from .rendering import Renderer
        self.renderer = Renderer(self)
        if replay is not None:
            self.open_replay(Path(replay), report_error=False)
        else:
            self._accept_snapshot(self._last_snapshot)
        self._draw()
        self._after_token = self.root.after(4, self._tick)

    def _build_controls(self) -> None:
        ttk = self.ttk
        panel = self.controls
        ttk.Label(panel, text="速度指令 (SI単位)", font=("TkDefaultFont", 10, "bold")).pack(anchor="w")
        mode_row = ttk.Frame(panel)
        mode_row.pack(fill="x", pady=2)
        ttk.Label(mode_row, text="並進入力").pack(side="left")
        self.input_mode_combo = ttk.Combobox(
            mode_row, textvariable=self.input_mode_var,
            values=("成分 (vx, vy)", "速さ・方向"), state="readonly", width=13,
        )
        self.input_mode_combo.pack(side="right")
        self.input_mode_combo.bind("<<ComboboxSelected>>", lambda _event: self._update_command_labels())
        self.command_entries: list[Any] = []
        self.command_labels: dict[str, Any] = {}
        for key, label in (("vx", "前進 vx [m/s]"), ("vy", "左向き vy [m/s]"), ("omega", "旋回 ω [rad/s]")):
            row = ttk.Frame(panel)
            row.pack(fill="x", pady=2)
            field_label = ttk.Label(row, text=label, width=18)
            field_label.pack(side="left")
            self.command_labels[key] = field_label
            entry = ttk.Entry(row, textvariable=self.command_vars[key], width=10)
            entry.pack(side="right")
            self.command_entries.append(entry)
        yaw_row = ttk.Frame(panel)
        yaw_row.pack(fill="x", pady=2)
        ttk.Label(yaw_row, text="旋回入力").pack(side="left")
        self.yaw_mode_combo = ttk.Combobox(yaw_row, textvariable=self.yaw_mode_var,
            values=("角速度", "姿勢角"), state="readonly", width=9)
        self.yaw_mode_combo.pack(side="right")
        self.yaw_mode_combo.bind("<<ComboboxSelected>>", self._change_yaw_mode)
        frame_row = ttk.Frame(panel)
        frame_row.pack(fill="x", pady=2)
        ttk.Label(frame_row, text="指令座標系").pack(side="left")
        self.frame_combo = ttk.Combobox(frame_row, textvariable=self.frame_var,
                                        values=("body", "world"), state="readonly", width=9)
        self.frame_combo.pack(side="right")

        ttk.Label(panel, text="マウス移動指令：上=+vx、左=+vy").pack(anchor="w", pady=(6, 0))
        self.velocity_pad = VelocityPad(panel, on_change=self._mouse_velocity, max_speed=1.0)
        self.velocity_pad.pack(fill="x")
        ttk.Label(panel, text="左ドラッグで指定・離すと保持／右クリックで並進0",
                  wraplength=230).pack(anchor="w")
        mouse_row = ttk.Frame(panel)
        mouse_row.pack(fill="x", pady=2)
        ttk.Label(mouse_row, text="外周の速さ [m/s]").pack(side="left")
        self.mouse_speed_entry = ttk.Entry(mouse_row, textvariable=self.mouse_max_speed_var, width=7)
        self.mouse_speed_entry.pack(side="left", padx=2)
        self.mouse_speed_button = ttk.Button(mouse_row, text="適用", command=self._apply_mouse_scale, width=4)
        self.mouse_speed_button.pack(side="right")

        ttk.Separator(panel).pack(fill="x", pady=8)
        ttk.Label(panel, text="試験シナリオ").pack(anchor="w")
        values = ("manual", *SCENARIOS.keys())
        self.scenario_combo = ttk.Combobox(panel, textvariable=self.scenario_var,
                                           values=values, state="readonly", width=24)
        self.scenario_combo.pack(fill="x", pady=3)
        self.scenario_combo.bind("<<ComboboxSelected>>", lambda _event: self._sync_command_state())
        self.scenario_description = ttk.Label(panel, text="手動指令", wraplength=220)
        self.scenario_description.pack(fill="x")

        speed_row = ttk.Frame(panel)
        speed_row.pack(fill="x", pady=(8, 3))
        ttk.Label(speed_row, text="表示速度").pack(side="left")
        ttk.Combobox(speed_row, textvariable=self.speed_var, values=("0.1", "1", "5"),
                     state="readonly", width=6).pack(side="right")

        buttons = ttk.Frame(panel)
        buttons.pack(fill="x", pady=4)
        ttk.Button(buttons, text="開始 / 再開", command=self.start).grid(row=0, column=0, sticky="ew", padx=2, pady=2)
        ttk.Button(buttons, text="一時停止", command=self.pause).grid(row=0, column=1, sticky="ew", padx=2, pady=2)
        ttk.Button(buttons, text="1ステップ", command=self.single_step).grid(row=1, column=0, sticky="ew", padx=2, pady=2)
        self.stop_command_button = ttk.Button(buttons, text="停止指令 (速度0)", command=self.stop_command)
        self.stop_command_button.grid(row=1, column=1, sticky="ew", padx=2, pady=2)
        ttk.Button(buttons, text="リセット", command=self.reset).grid(row=2, column=0, columnspan=2, sticky="ew", padx=2, pady=2)
        buttons.columnconfigure((0, 1), weight=1)

        ttk.Separator(panel).pack(fill="x", pady=8)
        ttk.Button(panel, text="物理設定を編集", command=self.open_settings).pack(fill="x", pady=2)
        config_buttons = ttk.Frame(panel)
        config_buttons.pack(fill="x")
        ttk.Button(config_buttons, text="設定保存", command=self.save_config).pack(side="left", expand=True, fill="x", padx=2)
        ttk.Button(config_buttons, text="設定読込", command=self.load_config).pack(side="left", expand=True, fill="x", padx=2)

        ttk.Separator(panel).pack(fill="x", pady=8)
        ttk.Checkbutton(panel, text="詳細ログ (1 kHz)", variable=self.detailed_var).pack(anchor="w")
        log_buttons = ttk.Frame(panel)
        log_buttons.pack(fill="x")
        ttk.Button(log_buttons, text="記録開始", command=self.start_recording).pack(side="left", expand=True, fill="x", padx=2)
        ttk.Button(log_buttons, text="記録終了", command=self.finish_recording).pack(side="left", expand=True, fill="x", padx=2)
        ttk.Button(panel, text="ログを再生", command=self.choose_replay).pack(fill="x", pady=(4, 2))
        self.exit_replay_button = ttk.Button(panel, text="再生を終了", command=self.exit_replay,
                                             state="disabled")
        self.exit_replay_button.pack(fill="x", pady=2)

    def _build_wheel_table(self, parent: Any) -> None:
        columns = ("angle", "target", "speed", "target_speed", "rpm", "current",
                   "torque", "normal", "slip_long", "slip_lat", "friction", "limits")
        labels = ("実角°", "目標°", "実速", "目標速", "rpm", "電流A",
                  "トルクNm", "荷重N", "縦滑り", "横滑り", "摩擦率", "制限")
        table_frame = self.ttk.LabelFrame(parent, text="各輪状態", padding=3)
        table_frame.pack(fill="both", expand=False, pady=(5, 0))
        scrollbar = self.ttk.Scrollbar(table_frame, orient="horizontal")
        self.wheel_table = self.ttk.Treeview(table_frame, columns=columns, show="tree headings",
                                             height=4, xscrollcommand=scrollbar.set)
        scrollbar.configure(command=self.wheel_table.xview)
        self.wheel_table.heading("#0", text="輪")
        self.wheel_table.column("#0", width=62, stretch=False)
        for column, label in zip(columns, labels):
            self.wheel_table.heading(column, text=label)
            self.wheel_table.column(column, width=62 if column != "limits" else 130, anchor="e")
        for name in WHEEL_ORDER:
            self.wheel_table.insert("", "end", iid=name, text=f"{name} / {MAIN_WHEEL_IDS[name]}")
        self.wheel_table.pack(fill="x")
        scrollbar.pack(fill="x")

    def _show_error(self, title: str, error: Exception | str) -> None:
        from tkinter import messagebox
        messagebox.showerror(title, str(error), parent=self.root)
        self.status_var.set(f"{title}: {error}")

    def _command(self) -> Command:
        try:
            values = {key: float(var.get()) for key, var in self.command_vars.items()}
        except ValueError as exc:
            raise ValueError("速度指令には数値を入力してください") from exc
        if not all(math.isfinite(value) for value in values.values()):
            raise ValueError("速度指令には有限値を入力してください")
        if self.input_mode_var.get() == "速さ・方向":
            speed = values["vx"]
            direction = math.radians(values["vy"])
            values["vx"] = speed * math.cos(direction)
            values["vy"] = speed * math.sin(direction)
        if self.yaw_mode_var.get() == "姿勢角":
            values["target_yaw"] = math.radians(values.pop("omega"))
            values["angular_velocity_limit"] = 10.0
        return Command(**values, frame=self.frame_var.get())

    def _change_yaw_mode(self, _event=None):
        angle_mode = self.yaw_mode_var.get() == "姿勢角"
        self.command_vars["omega"].set(f"{math.degrees(self.simulator.yaw):.6g}" if angle_mode else "0")
        self.command_labels["omega"].configure(text="機体姿勢 [deg]" if angle_mode else "旋回 ω [rad/s]")

    def _update_command_labels(self) -> None:
        new_mode = self.input_mode_var.get()
        old_mode = self._last_input_mode
        if new_mode != old_mode:
            try:
                first = float(self.command_vars["vx"].get())
                second = float(self.command_vars["vy"].get())
                if not math.isfinite(first) or not math.isfinite(second):
                    raise ValueError
            except ValueError:
                self.input_mode_var.set(old_mode)
                self._show_error("入力エラー", "入力形式を切り替える前に有限の数値を入力してください")
                return
            if old_mode == "成分 (vx, vy)":
                first, second = math.hypot(first, second), math.degrees(math.atan2(second, first))
            else:
                direction = math.radians(second)
                first, second = first * math.cos(direction), first * math.sin(direction)
            self.command_vars["vx"].set(f"{first:.9g}")
            self.command_vars["vy"].set(f"{second:.9g}")
            self._last_input_mode = new_mode
        polar = new_mode == "速さ・方向"
        self.command_labels["vx"].configure(text="速さ [m/s]" if polar else "前進 vx [m/s]")
        self.command_labels["vy"].configure(text="方向 [deg]" if polar else "左向き vy [m/s]")

    def _current_command(self) -> Command:
        name = self.scenario_var.get()
        return command_at(name, self.simulator.time) if name != "manual" else self._command()

    def _mouse_velocity(self, vx: float, vy: float) -> None:
        if self.replay_mode or self.scenario_var.get() != 'manual':
            return
        if self.input_mode_var.get() == "速さ・方向":
            first = math.hypot(vx, vy)
            second = math.degrees(math.atan2(vy, vx)) if first else 0.0
        else:
            first, second = vx, vy
        self.command_vars['vx'].set(f'{first:.6g}')
        self.command_vars['vy'].set(f'{second:.6g}')
        # The pad affects translation only. It neither starts time nor changes yaw.

    def _apply_mouse_scale(self) -> None:
        try:
            value = float(self.mouse_max_speed_var.get())
            if not math.isfinite(value) or value <= 0:
                raise ValueError('外周の速さは正の有限値にしてください')
            self.velocity_pad.set_max_speed(value)
        except ValueError as error:
            self._show_error('マウス操作範囲', error)

    def _sync_mouse_marker(self) -> None:
        try:
            command = self._command()
            self.velocity_pad.set_velocity(command.vx, command.vy)
        except ValueError:
            pass  # Incomplete numeric input must not interrupt drawing.

    def _sync_command_state(self) -> None:
        manual = self.scenario_var.get() == "manual" and not self.replay_mode
        state = "normal" if manual else "disabled"
        for entry in self.command_entries:
            entry.configure(state=state)
        self.input_mode_combo.configure(state="readonly" if manual else "disabled")
        self.frame_combo.configure(state="readonly" if manual else "disabled")
        self.yaw_mode_combo.configure(state="readonly" if manual else "disabled")
        self.velocity_pad.set_enabled(manual)
        self.mouse_speed_entry.configure(state=state)
        self.mouse_speed_button.configure(state=state)
        self._sync_mouse_marker()
        self.stop_command_button.configure(state="normal" if not self.replay_mode else "disabled")
        name = self.scenario_var.get()
        self.scenario_description.configure(text="手動指令" if name == "manual" else SCENARIOS.get(name, ""))

    def start(self) -> None:
        if self.replay_mode:
            if self.replay_index >= len(self.replay_snapshots) - 1:
                self.replay_index = 0
                self.history.clear()
                self.trajectory_x.clear()
                self.trajectory_y.clear()
                self._accumulator = 0.0
                self._accept_snapshot(self.replay_snapshots[0])
            self.running = True
            self.status_var.set("ログ再生中")
        else:
            try:
                self._current_command()
            except ValueError as exc:
                self._show_error("入力エラー", exc)
                return
            self.running = True
            self.status_var.set("計算中")
        self._last_wall = time.perf_counter()

    def pause(self) -> None:
        self.running = False
        self._accumulator = 0.0
        self.status_var.set("一時停止 (速度指令は保持)" if not self.replay_mode else "ログ再生を一時停止")

    def stop_command(self) -> None:
        if self.replay_mode:
            return
        self.scenario_var.set("manual")
        self.yaw_mode_var.set("角速度")
        self._change_yaw_mode()
        for var in self.command_vars.values():
            var.set("0.0")
        self.scenario_combo.configure(state="readonly")
        self._sync_command_state()
        self.status_var.set("停止指令を設定 (計算状態は変更なし)")

    def single_step(self) -> None:
        self.running = False
        self._accumulator = 0.0
        if self.replay_mode:
            if self.replay_index + 1 < len(self.replay_snapshots):
                self.replay_index += 1
                self._accept_snapshot(self.replay_snapshots[self.replay_index])
                self._draw()
            self.status_var.set("ログを1サンプル送り")
            return
        try:
            self._advance_one()
            self._draw()
            self.status_var.set("1ステップ実行")
        except (ValueError, RuntimeError) as exc:
            self._show_error("実行エラー", exc)

    def reset(self) -> None:
        self.running = False
        self._accumulator = 0.0
        self.finish_recording(silent=True)
        if self.replay_mode:
            self.replay_index = 0
            self.history.clear()
            self.trajectory_x.clear()
            self.trajectory_y.clear()
            if self.replay_snapshots:
                self._accept_snapshot(self.replay_snapshots[0])
            self.status_var.set("ログ先頭")
        else:
            self.simulator.reset()
            for var in self.command_vars.values():
                var.set("0.0")
            self.history.clear()
            self.trajectory_x.clear()
            self.trajectory_y.clear()
            self._accept_snapshot(self.simulator.snapshot())
            self.status_var.set("リセット済み")
        self._draw()

    def _advance_one(self) -> None:
        command = self._current_command()
        snapshot = self.simulator.step(command)
        if self.recorder is not None:
            self.recorder.record(command, snapshot)
        self._accept_snapshot(snapshot)
        if snapshot.get("status", "running") != "running":
            self.running = False
            self.status_var.set("モデル範囲外のため計算停止")

    def _tick(self) -> None:
        self._after_token = None
        if self._closed:
            return
        now = time.perf_counter()
        elapsed = max(0.0, now - self._last_wall)
        self._last_wall = now
        changed = False
        if self.running:
            speed = float(self.speed_var.get())
            self._accumulator += elapsed * speed
            if self.replay_mode:
                changed = self._advance_replay()
            else:
                steps = 0
                try:
                    deadline = time.perf_counter() + 0.006
                    while (self._accumulator + 1e-12 >= self.config.dt and steps < 500
                           and time.perf_counter() < deadline):
                        self._advance_one()
                        self._accumulator -= self.config.dt
                        steps += 1
                        if not self.running:
                            break
                    changed = steps > 0
                except (ValueError, RuntimeError) as exc:
                    self.running = False
                    self._show_error("実行エラー", exc)
        if changed:
            self._draw(force=False)
        if not self._closed:
            self._after_token = self.root.after(4, self._tick)

    def _advance_replay(self) -> bool:
        if not self.replay_snapshots:
            self.running = False
            return False
        target_time = float(self._last_snapshot.get("time", 0.0)) + self._accumulator
        changed = False
        steps = 0
        while self.replay_index + 1 < len(self.replay_snapshots) and steps < 500:
            following = self.replay_snapshots[self.replay_index + 1]
            if float(following.get("time", 0.0)) > target_time:
                break
            previous_time = float(self._last_snapshot.get("time", 0.0))
            self.replay_index += 1
            self._accept_snapshot(following)
            self._accumulator = max(0.0, target_time - float(following.get("time", previous_time)))
            target_time = float(following.get("time", previous_time)) + self._accumulator
            changed = True
            steps += 1
        if self.replay_index >= len(self.replay_snapshots) - 1:
            self.running = False
            self.status_var.set("ログ再生完了")
            self._accumulator = 0.0
        return changed

    def _accept_snapshot(self, snapshot: dict[str, Any]) -> None:
        if (float(snapshot['time']) < float(self._last_snapshot['time']) - 1e-10
                and hasattr(self, 'renderer')):
            self.renderer.reset()
        self._last_snapshot = snapshot
        if self.history:
            elapsed = float(snapshot['time']) - float(self.history[-1]['time'])
            if abs(elapsed) <= 1e-10:
                self.history[-1] = snapshot
                return
            if elapsed < 0:
                self.history.clear()
                self.trajectory_x.clear()
                self.trajectory_y.clear()
            elif elapsed < 0.01 - 1e-10:
                return
        self.history.append(snapshot)
        cutoff = float(snapshot.get("time", 0.0)) - 10.0
        while len(self.history) > 1 and float(self.history[0].get("time", 0.0)) < cutoff:
            self.history.popleft()
        self.trajectory_x.append(float(snapshot.get("x", 0.0)))
        self.trajectory_y.append(float(snapshot.get("y", 0.0)))

    @staticmethod
    def _wheel_map(snapshot: dict[str, Any]) -> dict[str, dict[str, Any]]:
        wheels = snapshot.get("wheels", [])
        if isinstance(wheels, dict):
            return wheels
        return {str(wheel.get("name", index)): wheel for index, wheel in enumerate(wheels)}

    def _draw(self, force: bool = True) -> None:
        snapshot = self._last_snapshot
        now = time.perf_counter()
        if force or now >= self._next_scene_wall:
            self._draw_world(snapshot)
            self._draw_robot(snapshot)
            self.renderer.present_scene()
            self._next_scene_wall = now + 1.0 / 30.0
        if force or now >= self._next_chart_wall:
            self._draw_history()
            self.renderer.present_history()
            self._next_chart_wall = now + 0.1
        if force or now >= self._next_table_wall:
            self._update_table(snapshot)
            self._sync_mouse_marker()
            self._next_table_wall = now + 0.1
        limits = [str(item) for item in snapshot.get("limits", [])]
        status = str(snapshot.get("status", "running"))
        self.limits_var.set("制限: " + (" / ".join(limits) if limits else "なし") + f"  状態: {status}")

    def _draw_world(self, snapshot: dict[str, Any]) -> None:
        self.renderer.draw_world(snapshot, self.trajectory_x, self.trajectory_y)

    def _draw_robot(self, snapshot: dict[str, Any]) -> None:
        self.renderer.draw_robot(snapshot)

    def _draw_history(self) -> None:
        self.renderer.draw_history(self.history, self.history_var.get())

    def _update_table(self, snapshot: dict[str, Any]) -> None:
        wheels = self._wheel_map(snapshot)
        for name in WHEEL_ORDER:
            wheel = wheels.get(name, {})
            limits = wheel.get("limits", [])
            if not isinstance(limits, (list, tuple)):
                limits = [limits] if limits else []
            values = (
                f"{math.degrees(float(wheel.get('angle', 0.0))):.1f}",
                f"{math.degrees(float(wheel.get('target_angle', 0.0))):.1f}",
                f"{float(wheel.get('speed', 0.0)):.2f}",
                f"{float(wheel.get('target_speed', 0.0)):.2f}",
                f"{float(wheel.get('motor_rpm', 0.0)):.0f}",
                f"{float(wheel.get('current', 0.0)):.2f}",
                f"{float(wheel.get('torque', 0.0)):.3f}",
                f"{float(wheel.get('normal_force', 0.0)):.2f}",
                f"{float(wheel.get('slip_long', 0.0)):.2f}",
                f"{float(wheel.get('slip_lat', 0.0)):.2f}",
                f"{float(wheel.get('friction_usage', 0.0)):.2f}",
                " / ".join(map(str, limits)),
            )
            self.wheel_table.item(name, values=values)

    def open_settings(self) -> None:
        if self.running or self.replay_mode:
            self._show_error("設定", "物理設定は計算停止中だけ編集できます")
            return
        window = self.tk.Toplevel(self.root)
        window.title("物理設定")
        window.transient(self.root)
        window.geometry("560x680")
        canvas = self.tk.Canvas(window, highlightthickness=0)
        scrollbar = self.ttk.Scrollbar(window, orient="vertical", command=canvas.yview)
        frame = self.ttk.Frame(canvas, padding=8)
        canvas.create_window((0, 0), window=frame, anchor="nw")
        canvas.configure(yscrollcommand=scrollbar.set)
        canvas.pack(side="left", fill="both", expand=True)
        scrollbar.pack(side="right", fill="y")
        entries: dict[str, Any] = {}
        values = self.config.to_dict()
        for row, (name, value) in enumerate(values.items()):
            source = "モデル仮定" if name in ASSUMED_PARAMETERS else "公開値/機体設定"
            self.ttk.Label(frame, text=name, width=29).grid(row=row, column=0, sticky="w", pady=1)
            variable = self.tk.StringVar(value=json.dumps(value) if name == "wheel_positions" else str(value))
            self.ttk.Entry(frame, textvariable=variable, width=18).grid(row=row, column=1, pady=1)
            self.ttk.Label(frame, text=source, foreground="#9a5b00" if name in ASSUMED_PARAMETERS else "#444444").grid(row=row, column=2, sticky="w", padx=6)
            entries[name] = variable
        frame.columnconfigure(1, weight=1)

        def apply() -> None:
            try:
                raw = {name: self._parse_config_value(name, variable.get(), values[name])
                       for name, variable in entries.items()}
                new_config = Config.from_dict(raw)
                new_config.validate()
                self._apply_config(new_config)
            except (TypeError, ValueError) as exc:
                self._show_error("設定エラー", exc)
                return
            window.destroy()

        self.ttk.Button(frame, text="適用してリセット", command=apply).grid(
            row=len(entries), column=0, columnspan=3, sticky="ew", pady=8)
        frame.update_idletasks()
        canvas.configure(scrollregion=canvas.bbox("all"))

    @staticmethod
    def _parse_config_value(name: str, text: str, original: Any) -> Any:
        try:
            if name == "wheel_positions":
                return json.loads(text)
            if isinstance(original, str):
                return text.strip()
            if isinstance(original, bool):
                return text.strip().lower() in ("1", "true", "yes", "on")
            if isinstance(original, int):
                return int(text)
            return float(text)
        except ValueError as exc:
            raise ValueError(f"{name} の値が不正です: {text}") from exc

    def _apply_config(self, config: Config) -> None:
        self.finish_recording(silent=True)
        self._accumulator = 0.0
        self.config = config
        self.simulator = Simulator(config)
        self.renderer.reset()
        self.history.clear()
        self.trajectory_x.clear()
        self.trajectory_y.clear()
        self._accept_snapshot(self.simulator.snapshot())
        self.status_var.set("設定を適用してリセットしました")
        self._draw()

    def save_config(self) -> None:
        from tkinter import filedialog
        path = filedialog.asksaveasfilename(parent=self.root, title="設定を保存",
                                            defaultextension=".json", filetypes=(("JSON", "*.json"),))
        if not path:
            return
        try:
            Path(path).write_text(json.dumps(self.config.to_dict(), ensure_ascii=False, indent=2) + "\n",
                                  encoding="utf-8")
            self.status_var.set(f"設定保存: {path}")
        except OSError as exc:
            self._show_error("設定保存エラー", exc)

    def load_config(self) -> None:
        from tkinter import filedialog
        if self.running or self.replay_mode:
            self._show_error("設定", "設定読込は計算停止中だけ実行できます")
            return
        path = filedialog.askopenfilename(parent=self.root, title="設定を読込",
                                          filetypes=(("JSON", "*.json"), ("すべて", "*.*")))
        if not path:
            return
        try:
            data = json.loads(Path(path).read_text(encoding="utf-8"))
            if isinstance(data, dict) and isinstance(data.get("config"), dict):
                data = data["config"]
            if not isinstance(data, dict):
                raise ValueError("設定JSONのルートはオブジェクトである必要があります")
            config = Config.from_dict(data)
            config.validate()
            self._apply_config(config)
        except (OSError, json.JSONDecodeError, TypeError, ValueError) as exc:
            self._show_error("設定読込エラー", exc)

    def start_recording(self) -> None:
        if self.replay_mode:
            self._show_error("記録", "ログ再生中は新しい記録を開始できません")
            return
        if self.recorder is not None:
            self.status_var.set(f"記録中: {self.recorder.directory}")
            return
        try:
            command = self._current_command()
            self.recorder = Recorder(self.config, scenario=self.scenario_var.get(),
                                     detailed=bool(self.detailed_var.get()))
            self.recorder.record(command, self._last_snapshot)
            self.status_var.set(f"記録開始: {self.recorder.directory}")
        except (OSError, ValueError, RuntimeError) as exc:
            if self.recorder is not None:
                self.recorder.finish("error")
                self.recorder = None
            self._show_error("記録開始エラー", exc)

    def finish_recording(self, silent: bool = False) -> None:
        if self.recorder is None:
            if not silent:
                self.status_var.set("記録は開始されていません")
            return
        recorder, self.recorder = self.recorder, None
        try:
            result = recorder.finish()
            if not silent:
                self.status_var.set(f"記録終了: {recorder.directory} ({result.get('completion', '完了')})")
        except OSError as exc:
            self._show_error("記録終了エラー", exc)

    def choose_replay(self) -> None:
        from tkinter import filedialog
        directory = filedialog.askdirectory(parent=self.root, title="ログディレクトリを選択")
        if directory:
            self.open_replay(Path(directory))

    def open_replay(self, directory: Path, *, report_error: bool = True) -> None:
        try:
            raw_config, snapshots = load_replay(directory)
            if not snapshots:
                raise ValueError("再生できるテレメトリがありません")
            config_data = raw_config.get("config", raw_config) if isinstance(raw_config, dict) else raw_config
            config = Config.from_dict(config_data)
            config.validate()
        except (OSError, ValueError, TypeError, json.JSONDecodeError) as exc:
            if not report_error:
                raise
            self._show_error("ログ読込エラー", exc)
            return
        self.finish_recording(silent=True)
        self.running = False
        self._accumulator = 0.0
        self.replay_mode = True
        self.config = config
        self.renderer.reset()
        self.replay_snapshots = snapshots
        self.replay_index = 0
        self.history.clear()
        self.trajectory_x.clear()
        self.trajectory_y.clear()
        self._accept_snapshot(snapshots[0])
        self.scenario_combo.configure(state="disabled")
        self.exit_replay_button.configure(state="normal")
        self._sync_command_state()
        self.status_var.set(f"ログ読込: {directory} ({len(snapshots)}サンプル)")
        self._draw()

    def exit_replay(self) -> None:
        if not self.replay_mode:
            return
        self.running = False
        self._accumulator = 0.0
        self.replay_mode = False
        self.replay_snapshots = []
        self.replay_index = 0
        self.simulator = Simulator(self.config)
        self.history.clear()
        self.trajectory_x.clear()
        self.trajectory_y.clear()
        self._accept_snapshot(self.simulator.snapshot())
        self.scenario_combo.configure(state="readonly")
        self.exit_replay_button.configure(state="disabled")
        self._sync_command_state()
        self.status_var.set("ログ再生を終了してシミュレーションをリセットしました")
        self._draw()

    def close(self) -> None:
        if self._closed:
            return
        self._closed = True
        if hasattr(self, "renderer"):
            self.renderer.close()
        self.running = False
        self.finish_recording(silent=True)
        if self._after_token is not None:
            try:
                self.root.after_cancel(self._after_token)
            except self.tk.TclError:
                pass
            self._after_token = None
        for canvas in (self.canvas, self.history_canvas):
            idle_id = getattr(canvas, "_idle_draw_id", None)
            if idle_id is not None:
                try:
                    canvas.get_tk_widget().after_cancel(idle_id)
                except self.tk.TclError:
                    pass
                canvas._idle_draw_id = None
        try:
            self.root.destroy()
        except self.tk.TclError:
            pass


def launch(replay: str | Path | None = None, config: Config | None = None) -> None:
    """GUIを起動し、replay指定時はログディレクトリを直ちに読み込む。"""
    import tkinter as tk

    root = tk.Tk()
    try:
        ChassisSimGUI(root, replay=replay, config=config)
    except Exception:
        root.destroy()
        raise
    root.mainloop()


__all__ = ["ChassisSimGUI", "launch"]
