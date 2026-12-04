"""Mainの5方向ボタンと上位指令をTCP RTTチャネルから操作するTk GUI。"""

import argparse
from functools import partial
import math
from pathlib import Path
from queue import Empty, SimpleQueue
import subprocess
import tempfile
import threading
import time
import tkinter as tk
from tkinter import ttk

from ui_shared.velocity_pad import VelocityPad

from .dualsense import DualSense, Intent, PadControl
from .imu_plot import ImuPlot
from .mouse_plot import MousePlot
from .wheel_plot import WheelPlot
from .main_rtt_gui_transport import (
    Command, DEFAULT_MANUAL_ACCEL, DEFAULT_MANUAL_LIMIT, MANUAL_MODE, MAX_MANUAL_ACCEL,
    MAX_OMEGA, MAX_TRANSLATION, MIN_MANUAL_ACCEL, MIN_MANUAL_LIMIT,
    RttClient, Transmission, limit_translation,
)
from .stlink import ROOT, list_probes, open_main_rtt


MODES = ("AI上位制御", "手動上位制御", "上位指令デバッグ", "4輪モーター試験", "ドリブラー試験",
         "キッカー自動試験", "キッカー手動試験", "周期確認", "操舵校正の確認", "電源／Fault")
OPERATIONS = {
    0: {16: "前ページ", 1: "概要へ", 4: "次ページ"},
    3: {8: "全輪 正転", 2: "全輪 逆転", 16: "操舵 −", 4: "操舵 ＋", 1: "初期校正"},
    4: {1: "ドリブラー"}, 5: {8: "充電", 16: "充電停止", 1: "ストレート", 2: "チップ"},
    9: {1: "Fault リセット"},
}
PAD = ((8, "↑", 0, 1, "Up"), (16, "←", 1, 0, "Left"), (1, "●", 1, 1, "Return"),
       (4, "→", 1, 2, "Right"), (2, "↓", 2, 1, "Down"))
MANUAL_REASONS = {
    "STOP": "停止指令", "SW7": "SW7の切替", "BUTTON": "ボタン入力", "RTT": "RTT指令の途絶・切替",
    "POWER": "給電状態または電源情報の異常", "FEEDBACK": "操舵・車輪帰還または校正状態の異常",
    "FAULT": "基板またはCANのFault", "LOOP": "Main制御ループの遅延", "CAN_TX": "CAN送信失敗",
    "ANGLE": "許容範囲に舵角候補なし", "MOVING": "開始時に車輪が停止していない",
    "FW_UPDATE": "周辺基板FW更新", "BOARD_RESET": "周辺基板リセット",
}
RETRY_DELAYS = (.5, 1.0, 2.0)
RETRY_SWD_KHZ = (1000, 1000, 400, 400)
MANUAL_LABEL = "6 · 機体の手動操作"
DEFAULT_DUALSENSE_SPEED = 3.0


class Console:
    def __init__(self, root, programmer=None, openocd=None):
        self.root = root
        self.programmer, self.openocd = programmer, openocd
        self.probes = {}
        self.searching = False
        self.discovery_events = SimpleQueue()
        self.client = None
        self.imu_plot = None
        self.mouse_plot = None
        self.wheel_plot = None
        self.retiring = None
        self.retry_due = None
        self.retry_attempt = 0
        self.online_since = None
        self.online = False
        self.mode = None
        self.previous_command_mode = MANUAL_MODE
        self.manual_status = None
        self.calibration_state = None
        self.calibrating = False
        self.manual_limit_supported = False
        self.manual_yaw = 0.0
        self.streaming = self.buttons_active = False
        self.once = self.key = 0
        self.pressed_at = 0
        self.release_job = None
        self.sliders = {}
        self.updating = True
        self.preview = tk.StringVar()
        self.last_sent = tk.StringVar(value="直近受理 —")
        self.status = tk.StringVar(value="未接続")
        self.input_status = tk.StringVar(value="入力元 —")
        self.mode_text = tk.StringVar(value="SW7 —")
        self.key_text = tk.StringVar(value="BTN 0x00 · 解放")
        self.probe_text = tk.StringVar()
        self.command_mode = tk.StringVar(value=MANUAL_LABEL)
        self.vision = tk.BooleanVar(value=True)
        self.stop_bit = tk.BooleanVar(value=True)
        self.details = tk.BooleanVar(value=False)
        self.manual_enable = tk.BooleanVar(value=False)
        self.manual_ff = tk.BooleanVar(value=True)
        self.manual_frame = tk.StringVar(value="body")
        self.manual_yaw_mode = tk.StringVar(value="角速度")
        self.manual_input = tk.StringVar(value="成分 (vx, vy)")
        self.gamepad_status = tk.StringVar(value="未接続")
        self.gamepad_operation = tk.StringVar(value="手動操作入力 GUI")
        self.gamepad_sticks = tk.StringVar(value="左 —\n右 —")
        self.gamepad_buttons = tk.StringVar(value="R1 —   L1 —   × —   △ —   Options —\n十字 —")
        self.gamepad_active = False
        self.manual_speed_settings = {
            False: (DEFAULT_MANUAL_LIMIT, DEFAULT_MANUAL_LIMIT),
            True: (DEFAULT_DUALSENSE_SPEED, DEFAULT_DUALSENSE_SPEED),
        }
        self.gamepad_control = PadControl()
        self.gamepad_intent = Intent()
        self.gamepad_last_poll = None
        self.gamepad_device = None
        try:
            self.gamepad_device = DualSense()
        except (ImportError, RuntimeError) as error:
            self.gamepad_status.set(f"初期化エラー · {error}")
        self.log_path = None
        try:
            directory = ROOT / "build/hardware"
            directory.mkdir(parents=True, exist_ok=True)
            with tempfile.NamedTemporaryFile(dir=directory, prefix="main-rtt-gui-", suffix=".log", delete=False) as file:
                self.log_path = Path(file.name)
        except OSError:
            pass
        root.title("4WS Main RTT")
        root.minsize(790, 630)
        root.geometry("970x765")
        style = ttk.Style(root)
        style.configure("Heading.TLabel", font=("Segoe UI", 12, "bold"))
        style.configure("Pad.TButton", padding=(4, 8))
        self.build()
        self.updating = False
        self.refresh()
        self.controls()
        self.poll_gamepad()
        self.write_log(f"GUIログ {self.log_path}" if self.log_path else "GUIログファイルを作成できませんでした")
        root.protocol("WM_DELETE_WINDOW", self.close)
        root.bind("<FocusOut>", self.focus_out, add="+")
        root.after(30, self.poll)
        root.after_idle(self.discover)

    def build(self):
        window = ttk.Frame(self.root, padding=14)
        window.pack(fill="both", expand=True)
        bar = ttk.Frame(window)
        bar.pack(fill="x", pady=(0, 10))
        ttk.Label(bar, text="4WS Main RTT", style="Heading.TLabel").pack(side="left", padx=(0, 15))
        self.probe_select = ttk.Combobox(bar, textvariable=self.probe_text, width=47, state="readonly")
        self.probe_select.pack(side="left", padx=(0, 5))
        self.probe_select.bind("<<ComboboxSelected>>", lambda _: self.controls())
        self.search_button = ttk.Button(bar, text="再検索", command=self.discover)
        self.search_button.pack(side="left", padx=(0, 5))
        self.connect_button = ttk.Button(bar, text="接続", command=self.connect)
        self.connect_button.pack(side="left")
        self.imu_button = ttk.Button(bar, text="IMU計測", command=self.open_imu_plot)
        self.imu_button.pack(side="left", padx=(6, 0))
        self.mouse_button = ttk.Button(bar, text="マウス計測", command=self.open_mouse_plot)
        self.mouse_button.pack(side="left", padx=(4, 0))
        self.wheel_button = ttk.Button(bar, text="車輪計測", command=self.open_wheel_plot)
        self.wheel_button.pack(side="left", padx=(4, 0))
        ttk.Label(bar, textvariable=self.status).pack(side="left", padx=10)

        panes = ttk.Frame(window)
        panes.pack(fill="x")
        panes.columnconfigure(1, weight=1)
        left_column = ttk.Frame(panes)
        left_column.grid(row=0, column=0, sticky="nsew", padx=(0, 12))
        left = ttk.LabelFrame(left_column, text="5方向ボタン", padding=12)
        left.pack(fill="x")
        ttk.Label(left, textvariable=self.mode_text).pack(anchor="w")
        pad = ttk.Frame(left, takefocus=True)
        pad.pack(pady=12)
        self.pad_buttons = {}
        for bit, arrow, row, col, binding in PAD:
            widget = ttk.Button(pad, text=arrow, width=12, style="Pad.TButton", takefocus=False)
            widget.grid(row=row, column=col, padx=2, pady=2)
            widget.bind("<ButtonPress-1>", lambda _e, bit=bit: self.press(bit, pad))
            widget.bind("<ButtonRelease-1>", lambda _e, bit=bit: self.release(bit))
            pad.bind(f"<KeyPress-{binding}>", lambda _e, bit=bit: self.press(bit, pad))
            pad.bind(f"<KeyRelease-{binding}>", lambda _e, bit=bit: self.release(bit))
            self.pad_buttons[bit] = (widget, arrow)
        ttk.Label(left, textvariable=self.key_text, font=("Consolas", 11)).pack(anchor="w")
        ttk.Label(left, text="矢印・Enterでも操作できます").pack(anchor="w", pady=(5, 0))
        ttk.Button(left, text="ボタン操作を解除", command=self.release_remote).pack(anchor="w", pady=(12, 0))
        self.calibration_button = ttk.Button(left, text="操舵初期校正", command=self.toggle_calibration)
        self.calibration_button.pack(anchor="w", pady=(6, 0))

        gamepad = ttk.LabelFrame(left_column, text="DualSense", padding=8)
        gamepad.pack(fill="x", pady=(8, 0))
        ttk.Label(gamepad, textvariable=self.gamepad_status, wraplength=244).pack(anchor="w")
        ttk.Label(gamepad, textvariable=self.gamepad_operation).pack(anchor="w")
        ttk.Label(gamepad, textvariable=self.gamepad_sticks).pack(anchor="w", pady=(4, 0))
        ttk.Label(gamepad, textvariable=self.gamepad_buttons, wraplength=244).pack(anchor="w")

        right = ttk.LabelFrame(panes, text="上位指令", padding=12)
        right.grid(row=0, column=1, sticky="nsew")
        ttk.Label(right, textvariable=self.input_status).pack(anchor="w")
        header = ttk.Frame(right)
        header.pack(fill="x")
        header.columnconfigure(0, weight=1)
        header.columnconfigure(1, weight=1)
        mode = ttk.Combobox(header, values=("3 · 極座標速度", "5 · 4輪速度・操舵角", MANUAL_LABEL),
                            textvariable=self.command_mode, state="readonly", width=19)
        mode.grid(row=0, column=0, sticky="ew", padx=(4, 10))
        mode.bind("<<ComboboxSelected>>", self.change_mode)
        self.slider(header, "rate", "連続送信レート", 50, 200, 1, 50, "Hz", 0, 1)

        self.settings = ttk.Frame(right)
        self.settings.pack(fill="x")
        self.settings.columnconfigure(0, weight=1)
        self.polar, self.wheels, self.manual = (ttk.Frame(self.settings) for _ in range(3))
        for view in (self.polar, self.wheels, self.manual):
            view.grid(row=0, column=0, sticky="ew")
            for col in (0, 1):
                view.columnconfigure(col, weight=1, uniform="input")
        self.slider(self.polar, "speed", "並進速度", 0, 5, .001, 0, "m/s", 0, 0)
        self.slider(self.polar, "direction", "進行方向", -360, 360, .1, 0, "°", 0, 1)
        self.slider(self.polar, "heading", "機体目標方位", -360, 360, .1, 0, "°", 1, 0)
        for i in range(4):
            self.slider(self.wheels, f"v{i}", f"G{i} 周速度", -5, 5, .001, 0, "m/s", i, 0)
            self.slider(self.wheels, f"a{i}", f"G{i} 操舵角", -1800, 1800, .1, 0, "°", i, 1)
        self.build_manual()

        self.flags = flags = ttk.Frame(right)
        flags.pack(fill="x", pady=5)
        for label, var in (("Vision 有効", self.vision), ("停止ビット", self.stop_bit)):
            ttk.Checkbutton(flags, text=label, variable=var, command=self.refresh).pack(side="left", padx=4)
        ttk.Checkbutton(flags, text="共通フィールド", variable=self.details, command=self.show_details).pack(side="right")
        self.common = ttk.Frame(right)
        for col in (0, 1):
            self.common.columnconfigure(col, weight=1, uniform="common")
        for i, (key, name, low, high, step, unit) in enumerate((
            ("vision_x", "Vision X", -32.767, 32.767, .001, "m"), ("vision_y", "Vision Y", -32.767, 32.767, .001, "m"),
            ("vision_age", "Vision 経過", 0, 65535, 1, "ms"), ("vision_yaw", "Vision 方位", -180, 180, .1, "°"),
            ("dribble", "ドリブラー出力", 0, 100, 5, "%"), ("kick", "キック出力", 0, 100, 5, "%"),
        )):
            self.slider(self.common, key, name, low, high, step, 0, unit, i // 2, i % 2)
        self.send_bar = ttk.Frame(right)
        self.send_bar.pack(fill="x", pady=5)
        self.send_button = ttk.Button(self.send_bar, text="単発送信", command=self.send_once)
        self.stream_button = ttk.Button(self.send_bar, text="連続送信", command=lambda: self.set_stream(True))
        self.stop_button = ttk.Button(self.send_bar, text="送信停止", command=lambda: self.set_stream(False))
        for widget in (self.send_button, self.stream_button, self.stop_button):
            widget.pack(side="left", padx=(0, 5))
        for value in (self.preview, self.last_sent):
            preview = ttk.Label(right, textvariable=value, font=("Consolas", 10), padding=(0, 2))
            preview.pack(fill="x")
            preview.bind("<Configure>", lambda event: event.widget.configure(wraplength=event.width))

        log = ttk.LabelFrame(window, text="送受信ログ", padding=8)
        log.pack(fill="both", expand=True, pady=(10, 0))
        self.log = tk.Text(log, height=4, wrap="word", font=("Consolas", 10), state="disabled")
        scroll = ttk.Scrollbar(log, orient="vertical", command=self.log.yview)
        self.log.configure(yscrollcommand=scroll.set)
        scroll.pack(side="right", fill="y")
        self.log.pack(side="left", fill="both", expand=True)
        self.change_mode()

    def build_manual(self):
        ttk.Label(self.manual, text="上 +vx、左 +vy。離すと保持、右クリックで並進ゼロ").grid(
            row=0, column=0, columnspan=2, sticky="w", pady=(6, 2))
        self.velocity_pad = VelocityPad(self.manual, self.mouse_velocity, max_speed=DEFAULT_MANUAL_LIMIT, height=128)
        self.velocity_pad.grid(row=1, column=0, columnspan=2, sticky="ew")
        self.slider(self.manual, "pad_max", "パッド外周速度", MIN_MANUAL_LIMIT, MAX_TRANSLATION, .01,
                    DEFAULT_MANUAL_LIMIT, "m/s", 2, 0)
        inputs = ttk.Combobox(self.manual, textvariable=self.manual_input, values=("成分 (vx, vy)", "速さ・方向"),
                              state="readonly", width=14)
        inputs.grid(row=2, column=1, padx=4, sticky="ew")
        inputs.bind("<<ComboboxSelected>>", lambda _: self.manual_input_changed())
        self.cartesian = ttk.Frame(self.manual)
        self.manual_polar = ttk.Frame(self.manual)
        for row in (self.cartesian, self.manual_polar):
            row.columnconfigure((0, 1), weight=1, uniform="manual_components")
        self.slider(self.cartesian, "vx", "前進 vx", -MAX_TRANSLATION, MAX_TRANSLATION, .001, 0, "m/s", 0, 0)
        self.slider(self.cartesian, "vy", "左移動 vy", -MAX_TRANSLATION, MAX_TRANSLATION, .001, 0, "m/s", 0, 1)
        self.slider(self.manual_polar, "manual_speed", "並進速度", 0, MAX_TRANSLATION, .001, 0, "m/s", 0, 0)
        self.slider(self.manual_polar, "manual_dir", "進行方向", -360, 360, .1, 0, "°", 0, 1)

        frame = ttk.Combobox(self.manual, textvariable=self.manual_frame, values=("body", "world"),
                             state="readonly", width=7)
        frame.grid(row=4, column=0, sticky="ew", padx=4)
        frame.bind("<<ComboboxSelected>>", lambda _: self.refresh())
        yaw = ttk.Combobox(self.manual, textvariable=self.manual_yaw_mode, values=("角速度", "姿勢角"),
                           state="readonly", width=8)
        yaw.grid(row=4, column=1, sticky="ew", padx=4)
        yaw.bind("<<ComboboxSelected>>", lambda _: self.manual_yaw_changed())
        self.omega_row, self.heading_row = ttk.Frame(self.manual), ttk.Frame(self.manual)
        for row in (self.omega_row, self.heading_row):
            row.columnconfigure(0, weight=1)
        self.slider(self.omega_row, "omega", "旋回角速度", -MAX_OMEGA, MAX_OMEGA, .001, 0, "rad/s", 0, 0)
        self.slider(self.heading_row, "manual_heading", "機体目標方位", -360, 360, .1, 0, "°", 0, 0)
        self.cartesian.grid(row=3, column=0, columnspan=2, sticky="ew")
        self.omega_row.grid(row=5, column=0, columnspan=2, sticky="ew")
        self.arm = ttk.Checkbutton(self.manual, text="駆動許可", variable=self.manual_enable, command=self.refresh)
        self.arm.grid(row=6, column=0, sticky="w", padx=4)
        ttk.Button(self.manual, text="ゼロ指令", command=self.manual_zero).grid(row=6, column=1, sticky="e", padx=4)
        cap = ttk.Frame(self.manual)
        cap.grid(row=7, column=0, columnspan=2, sticky="ew")
        cap.columnconfigure((0, 1), weight=1)
        self.slider(cap, "manual_limit", "速度上限（並進・各輪）", MIN_MANUAL_LIMIT, MAX_TRANSLATION, .01,
                    DEFAULT_MANUAL_LIMIT, "m/s", 0, 0)
        self.slider(cap, "manual_accel", "機体加速度上限", MIN_MANUAL_ACCEL, MAX_MANUAL_ACCEL, .1,
                    DEFAULT_MANUAL_ACCEL, "m/s²", 0, 1)
        ttk.Checkbutton(cap, text="荷重移動FF", variable=self.manual_ff, command=self.refresh).grid(
            row=1, column=0, sticky="w", padx=4)

    def slider(self, parent, key, title, low, high, step, default, unit, row, col):
        frame = ttk.Frame(parent, padding=(4, 4))
        frame.grid(row=row, column=col, sticky="ew")
        caption = ttk.Frame(frame)
        caption.pack(fill="x")
        ttk.Label(caption, text=title).pack(side="left")
        text = tk.StringVar()
        ttk.Label(caption, textvariable=text, font=("Consolas", 10)).pack(side="right")
        value = tk.DoubleVar(value=default)
        digits = len(str(step).partition(".")[2])
        self.sliders[key] = value, step

        def changed(_=None):
            snapped = round(value.get() / step) * step
            text.set(f"{snapped:.{digits}f} {unit}")
            if not self.updating:
                self.refresh()

        ttk.Scale(frame, from_=low, to=high, variable=value).pack(fill="x")
        value.trace_add("write", lambda *_: changed())
        changed()

    def read(self, name):
        value, step = self.sliders[name]
        return round(value.get() / step) * step

    def change_mode(self, _=None):
        mode = int(self.command_mode.get()[0])
        if MANUAL_MODE in (mode, self.previous_command_mode) and mode != self.previous_command_mode:
            self.streaming = False
            self.clear_manual_permission("指令種別の切替")
        self.previous_command_mode = mode
        for key, view in ((3, self.polar), (5, self.wheels), (MANUAL_MODE, self.manual)):
            if key == mode:
                view.grid()
            else:
                view.grid_remove()
        if mode == MANUAL_MODE:
            self.flags.pack_forget()
            self.common.pack_forget()
        else:
            self.flags.pack(fill="x", pady=5, before=self.send_bar)
            self.show_details()
        if not self.updating:
            self.refresh()
            self.controls()

    def switch_gamepad(self, connected):
        speed_fields = ("manual_limit", "pad_max")
        self.manual_speed_settings[self.gamepad_active] = tuple(self.read(key) for key in speed_fields)
        self.gamepad_active = connected
        reason = "DualSense接続 · 操作入力の切替" if connected else "DualSense切断 · 操作入力の切替"
        if self.previous_command_mode == MANUAL_MODE:
            if self.calibrating:
                self.toggle_calibration()
            if self.streaming:
                self.set_stream(False, reason)
            else:
                self.clear_manual_permission(reason)
        self.updating = True
        for key, value in zip(speed_fields, self.manual_speed_settings[connected]):
            self.sliders[key][0].set(value)
        self.updating = False
        if self.previous_command_mode == MANUAL_MODE:
            self.manual_zero()
        self.write_log(reason)
        self.controls()

    def poll_gamepad(self):
        if not self.gamepad_device:
            return
        sample = self.gamepad_device.poll()
        now = time.monotonic()
        connected = sample is not None
        if self.gamepad_active != connected:
            self.switch_gamepad(connected)
        if (connected and self.gamepad_last_poll is not None and now - self.gamepad_last_poll >= .15
                and self.previous_command_mode == MANUAL_MODE and self.streaming):
            self.set_stream(False, "DualSense入力更新の途絶")
        self.gamepad_last_poll = now
        if not connected:
            self.show_gamepad_input(None)
            self.gamepad_operation.set("手動操作入力 GUI")
            return
        self.show_gamepad_input(sample)
        if self.previous_command_mode != MANUAL_MODE:
            self.gamepad_operation.set("機体の手動操作で使用")
            return
        if self.calibrating and sample.cross:
            self.toggle_calibration()
        focused = self.root.focus_get() is not None
        if not focused and self.manual_enable.get():
            self.set_stream(False, "ウィンドウからフォーカスが外れた")
        intent = self.gamepad_control.update(sample, now=now, can_drive=self.can_arm() and focused,
                                             can_calibrate=self.can_calibrate() and focused and not self.calibrating)
        if self.manual_enable.get() and not intent.enabled:
            self.manual_enable.set(False)
            self.write_log("駆動許可を解除 · DualSenseのR1解放または停止")
        elif not self.manual_enable.get() and intent.enabled:
            self.manual_enable.set(True)
        if intent.enabled:
            operation = "駆動許可"
        elif not self.streaming:
            operation = "送信停止中"
        elif not self.can_arm():
            operation = "Mainの駆動準備待ち"
        else:
            operation = "中立からR1で駆動許可"
        self.gamepad_operation.set(operation)
        if intent.toggle_frame and focused and not self.calibrating:
            self.manual_frame.set("world" if self.manual_frame.get() == "body" else "body")
        if intent.calibrate:
            self.toggle_calibration()
        if intent != self.gamepad_intent or intent.toggle_frame:
            self.gamepad_intent = intent
            self.refresh()
        self.controls()

    def show_gamepad_input(self, sample):
        if sample is None:
            self.gamepad_status.set("未接続")
            self.gamepad_sticks.set("左 —\n右 —")
            self.gamepad_buttons.set("R1 —   L1 —   × —   △ —   Options —\n十字 —")
            return
        self.gamepad_status.set(f"接続中 · {self.gamepad_device.name}")
        # 不感帯適用前の読み取り値を、操作と同じ前・左が正の向きで表示する。
        left_x, left_y, right_x, right_y = (
            round(-value * 100 / 32768) for value in (sample.left_x, sample.left_y, sample.right_x, sample.right_y)
        )
        self.gamepad_sticks.set(f"左  前 {left_y:+4d}%  左 {left_x:+4d}%\n右  上 {right_y:+4d}%  左 {right_x:+4d}%")
        buttons = (("R1", sample.r1), ("L1", sample.l1), ("×", sample.cross),
                   ("△", sample.triangle), ("Options", sample.options))
        dpad = " ".join(label for label, pressed in zip("↑↓←→", (sample.up, sample.down, sample.left, sample.right))
                        if pressed) or "—"
        self.gamepad_buttons.set("   ".join(f"{name} {'押' if pressed else '離'}" for name, pressed in buttons)
                                 + f"\n十字 {dpad}")

    def manual_input_changed(self):
        polar = self.manual_input.get() == "速さ・方向"
        vx, vy = self.manual_velocity(polar=not polar)
        (self.cartesian if polar else self.manual_polar).grid_remove()
        (self.manual_polar if polar else self.cartesian).grid(row=3, column=0, columnspan=2, sticky="ew")
        self.mouse_velocity(vx, vy)

    def manual_yaw_changed(self):
        heading = self.manual_yaw_mode.get() == "姿勢角"
        (self.omega_row if heading else self.heading_row).grid_remove()
        (self.heading_row if heading else self.omega_row).grid(row=5, column=0, columnspan=2, sticky="ew")
        if heading:
            self.sliders["manual_heading"][0].set(self.manual_yaw)
        else:
            self.sliders["omega"][0].set(0)

    def manual_velocity(self, polar=None):
        if polar is None:
            polar = self.manual_input.get() == "速さ・方向"
        if polar:
            speed, angle = self.read("manual_speed"), math.radians(self.read("manual_dir"))
            return speed * math.cos(angle), speed * math.sin(angle)
        return limit_translation(self.read("vx"), self.read("vy"))

    def mouse_velocity(self, vx, vy):
        self.updating = True
        self.sliders["vx"][0].set(vx)
        self.sliders["vy"][0].set(vy)
        self.sliders["manual_speed"][0].set(math.hypot(vx, vy))
        self.sliders["manual_dir"][0].set(math.degrees(math.atan2(vy, vx)))
        self.updating = False
        self.refresh()

    def manual_zero(self):
        self.updating = True
        self.manual_yaw_mode.set("角速度")
        self.manual_yaw_changed()
        self.mouse_velocity(0, 0)

    def show_details(self):
        if self.details.get():
            self.common.pack(fill="x", before=self.send_bar)
        else:
            self.common.pack_forget()

    def refresh(self):
        mode = int(self.command_mode.get()[0])
        if mode == MANUAL_MODE:
            gamepad = self.gamepad_active
            limit = self.read("manual_limit")
            pad_speed = min(self.read("pad_max"), limit)
            vx, vy = ((self.gamepad_intent.vx * pad_speed, self.gamepad_intent.vy * pad_speed)
                      if gamepad else self.manual_velocity())
            vx, vy = limit_translation(vx, vy, limit)
            if self.velocity_pad.max_speed != pad_speed:
                self.velocity_pad.set_max_speed(pad_speed)
            self.velocity_pad.set_velocity(vx, vy)
            heading = not gamepad and self.manual_yaw_mode.get() == "姿勢角"
            omega = self.gamepad_intent.yaw * MAX_OMEGA if gamepad else self.read("omega")
            command = Command(mode=mode, vx=vx, vy=vy, heading=self.read("manual_heading"),
                              omega=0 if heading else omega, world=self.manual_frame.get() == "world",
                              use_heading=heading, vision=False, stop=not self.manual_enable.get(), manual_limit=limit,
                              manual_accel=self.read("manual_accel"), manual_ff=self.manual_ff.get())
            yaw = f"HEAD {command.heading:+.1f}°" if heading else f"ω {command.omega:+.3f} rad/s"
            target = (f"{self.manual_frame.get()}  vx {vx:+.3f}  vy {vy:+.3f} m/s  {yaw}  上限 {limit:.2f} m/s"
                      f"  A {command.manual_accel:.1f} m/s²  FF {int(command.manual_ff)}")
        else:
            command = Command(mode=mode, speed=self.read("speed"), direction=self.read("direction"), heading=self.read("heading"),
                wheels=tuple((self.read(f"v{i}"), self.read(f"a{i}")) for i in range(4)), vision=self.vision.get(),
                stop=self.stop_bit.get(), vision_x=self.read("vision_x"), vision_y=self.read("vision_y"),
                vision_age=int(self.read("vision_age")), vision_yaw=self.read("vision_yaw"),
                dribble=int(self.read("dribble")), kick=int(self.read("kick")))
        if mode == 3:
            target = f"V {command.speed:.3f} m/s  DIR {command.direction:.1f}°  HEAD {command.heading:.1f}°"
        elif mode == 5:
            target = "  ".join(f"G{i} {v:.3f}/{a:.1f}°" for i, (v, a) in enumerate(command.wheels))
        summary = f"CMD {mode}  {target}  VIS {int(command.vision)}  STOP {int(command.stop)}"
        if command.vision and (command.vision_x or command.vision_y or command.vision_yaw or command.vision_age):
            summary += (f"  XY {command.vision_x:.3f}/{command.vision_y:.3f} m"
                        f"  {command.vision_yaw:.1f}°  {command.vision_age} ms")
        if command.kick or command.dribble:
            summary += f"  DR {command.dribble}%  K {command.kick}%"
        self.preview.set(summary)
        if self.client:
            self.client.update(Transmission(command.packet(), int(self.read("rate")), self.streaming, self.once,
                                            self.buttons_active, self.key, summary, self.calibrating))

    def toggle_calibration(self):
        if self.calibrating:
            self.calibrating = False
        elif self.can_calibrate():
            self.calibrating = True
            self.release_remote()
            self.write_log("全4軸の操舵初期校正を要求")
        self.refresh()
        self.controls()

    def can_calibrate(self):
        return (self.online and self.mode in (0, 1, 2, 3) and self.calibration_state is not None
                and not self.streaming and not self.key)

    def press(self, bit, pad):
        if self.online and self.mode is not None and 0 <= self.mode <= 9 and not self.key and not self.calibrating:
            pad.focus_set()
            self.key, self.pressed_at = bit, time.monotonic()
            self.buttons_active = True
            self.key_text.set(f"BTN 0x{bit:02X} · 押下")
            self.pad_buttons[bit][0].state(["pressed"])
            self.refresh()
        return "break"

    def release(self, bit):
        if self.key == bit and self.release_job is None:
            delay = max(0, round((.085 - (time.monotonic() - self.pressed_at)) * 1000))
            self.release_job = self.root.after(delay, self.release_key)
        return "break"

    def release_key(self):
        if self.release_job is not None:
            self.root.after_cancel(self.release_job)
            self.release_job = None
        if self.key:
            self.pad_buttons[self.key][0].state(["!pressed"])
        self.key = 0
        self.key_text.set("BTN 0x00 · 解放")
        self.refresh()

    def release_remote(self):
        self.buttons_active = False
        self.release_key()

    def focus_out(self, _):
        if self.key or self.manual_enable.get():
            self.root.after_idle(self.release_if_unfocused)

    def release_if_unfocused(self):
        if self.root.focus_get() is None:
            if self.key:
                self.release_remote()
            if self.manual_enable.get():
                self.set_stream(False, "ウィンドウからフォーカスが外れた")

    def clear_manual_permission(self, reason):
        self.gamepad_control.reset()
        self.gamepad_intent = Intent()
        if self.manual_enable.get():
            self.manual_enable.set(False)
            self.write_log(f"駆動許可を解除 · {reason}")

    def set_stream(self, active, reason="送信停止"):
        if not active or self.online:
            if self.previous_command_mode == MANUAL_MODE:
                self.clear_manual_permission(reason)
                if not active and self.streaming and self.online:
                    self.once += 1
            self.streaming = active
            self.refresh()
            self.controls()
            self.write_log("連続送信を開始" if active else "連続送信を停止")

    def send_once(self):
        if self.online:
            self.once += 1
            self.refresh()

    def open_imu_plot(self):
        if self.imu_plot is None:
            self.imu_plot = ImuPlot(self.root, self.close_imu_plot)
        else:
            self.imu_plot.window.lift()

    def close_imu_plot(self):
        self.imu_plot = None

    def open_mouse_plot(self):
        if self.mouse_plot is None:
            self.mouse_plot = MousePlot(self.root, self.close_mouse_plot)
        else:
            self.mouse_plot.window.lift()

    def close_mouse_plot(self):
        self.mouse_plot = None

    def open_wheel_plot(self):
        if self.wheel_plot is None:
            self.wheel_plot = WheelPlot(self.root, self.close_wheel_plot)
        else:
            self.wheel_plot.window.lift()

    def close_wheel_plot(self):
        self.wheel_plot = None

    def controls(self):
        self.imu_button.configure(state="normal" if self.online else "disabled")
        self.mouse_button.configure(state="normal" if self.online else "disabled")
        self.wheel_button.configure(state="normal" if self.online else "disabled")
        manual = self.previous_command_mode == MANUAL_MODE
        gamepad = self.gamepad_active
        manual_available = self.mode == 2 and self.manual_limit_supported
        can_send = self.online and not self.streaming and not self.calibrating
        self.send_button.configure(state="normal" if can_send and not manual else "disabled")
        self.stream_button.configure(state="normal" if can_send and (not manual or manual_available) else "disabled")
        self.stop_button.configure(state="normal" if self.streaming else "disabled")
        self.arm.configure(state="normal" if not gamepad and self.can_arm() else "disabled")
        if self.velocity_pad.enabled == gamepad:
            self.velocity_pad.set_enabled(not gamepad)
        self.calibration_button.configure(text="操舵校正を中止" if self.calibrating else "操舵初期校正",
                                          state="normal" if self.calibrating or self.can_calibrate() else "disabled")
        available = not (self.searching or self.retiring or self.client or self.retry_due is not None)
        self.probe_select.configure(state="readonly" if available and self.probes else "disabled")
        self.search_button.configure(state="normal" if available else "disabled")
        connect_allowed = self.client or self.retry_due is not None or (available and self.probe_text.get() in self.probes)
        self.connect_button.configure(text="切断" if self.client else "再接続を中止" if self.retry_due is not None else "接続",
                                      state="normal" if connect_allowed else "disabled")
        allowed = self.online and self.mode is not None and 0 <= self.mode <= 9 and not self.calibrating
        operations = OPERATIONS.get(0 if self.mode in (0, 1, 2) else 5 if self.mode == 6 else self.mode, {})
        for bit, (widget, arrow) in self.pad_buttons.items():
            widget.configure(text=f"{arrow}\n{operations.get(bit, '—')}", state="normal" if allowed else "disabled")

    def can_arm(self):
        return (self.previous_command_mode == MANUAL_MODE and self.online and self.streaming and self.mode == 2
                and self.manual_limit_supported and self.manual_status in ("READY", "ACTIVE"))

    def discover(self):
        if self.searching or self.client or self.retiring or self.retry_due is not None:
            return
        self.searching = True
        self.status.set("ST-Linkを検索中")
        self.controls()

        def search():
            try:
                probes = list_probes(self.programmer)
                self.discovery_events.put((probes, None))
            except (OSError, subprocess.TimeoutExpired) as error:
                self.discovery_events.put(((), str(error)))

        threading.Thread(target=search, name="ST-Link discovery", daemon=True).start()

    def update_probes(self, probes, error):
        self.searching = False
        selected = self.probe_text.get()
        self.probes = {probe.label: probe for probe in probes}
        self.probe_select.configure(values=tuple(self.probes))
        if len(probes) == 1:
            self.probe_text.set(probes[0].label)
            self.connect()
            return
        self.probe_text.set(selected if selected in self.probes else "")
        self.status.set("検索エラー" if error else "ST-Linkを選択" if probes else "ST-Linkが見つかりません")
        if error:
            self.write_log(error)
        self.controls()

    def connect(self):
        if self.client or self.retry_due is not None:
            self.disconnect()
            return
        if self.retiring or self.searching:
            return
        self.retry_attempt = 0
        self.start_link()

    def start_link(self):
        probe = self.probes.get(self.probe_text.get())
        if probe is None:
            return
        self.once = 0
        swd_khz = RETRY_SWD_KHZ[self.retry_attempt]
        self.client = RttClient(connector=partial(open_main_rtt, probe.serial, openocd=self.openocd, swd_khz=swd_khz))
        self.status.set("接続確認中")
        self.write_log(f"ST-Link {probe.serial} へ接続 · SWD {swd_khz} kHz")
        self.refresh()
        self.controls()

    def disconnect(self, error=False):
        if self.imu_plot is not None:
            self.imu_plot.stop()
        if self.mouse_plot is not None:
            self.mouse_plot.stop()
        if self.wheel_plot is not None:
            self.wheel_plot.stop()
        if self.online_since is not None and time.monotonic() - self.online_since >= 5:
            self.retry_attempt = 0
        self.online_since = None
        self.retry_due = None
        if self.client:
            self.client.close()
            self.retiring = self.client
        self.client = None
        self.mode = None
        self.manual_status = None
        self.calibration_state = None
        self.calibrating = False
        self.manual_limit_supported = False
        self.manual_yaw = 0.0
        self.clear_manual_permission("RTT切断")
        self.online = self.streaming = False
        self.release_remote()
        self.status.set("接続エラー" if error else "未接続")
        self.mode_text.set("SW7 —")
        self.input_status.set("入力元 —")
        self.last_sent.set("直近受理 —")
        if error and self.retry_attempt < len(RETRY_DELAYS):
            delay = RETRY_DELAYS[self.retry_attempt]
            self.retry_attempt += 1
            self.retry_due = time.monotonic() + delay
            self.status.set(f"再接続待ち {self.retry_attempt}/{len(RETRY_DELAYS)}")
            self.write_log(f"{delay:g} 秒後にRTT再接続 · 指令送信は停止状態")
        self.controls()

    def write_log(self, message):
        if self.log_path:
            try:
                with self.log_path.open("a", encoding="utf-8") as file:
                    file.write(f"{time.strftime('%Y-%m-%d %H:%M:%S')}  {message}\n")
            except OSError:
                self.log_path = None
        self.log.configure(state="normal")
        self.log.insert("end", f"{time.strftime('%H:%M:%S')}  {message}\n")
        if int(self.log.index("end-1c").split(".")[0]) > 300:
            self.log.delete("1.0", "51.0")
        self.log.see("end")
        self.log.configure(state="disabled")

    def poll(self):
        if self.retiring and not self.retiring.thread.is_alive():
            self.retiring = None
            self.controls()
        if self.retry_due is not None and self.retiring is None and time.monotonic() >= self.retry_due:
            self.retry_due = None
            self.start_link()
        try:
            self.update_probes(*self.discovery_events.get_nowait())
        except Empty:
            pass
        while self.client:
            try:
                event, data = self.client.events.get_nowait()
            except Empty:
                break
            if event == "connected":
                self.online = True
                self.online_since = time.monotonic()
                self.status.set("接続中")
                self.controls()
                self.write_log("Main RTTの応答を確認")
            elif event == "mode":
                if self.calibrating:
                    self.calibrating = False
                    self.write_log("SW7の切替で操舵校正を中止")
                self.mode = data
                if self.previous_command_mode == MANUAL_MODE and self.streaming and data != 2:
                    self.set_stream(False, "SW7の切替")
                self.release_remote()
                name = MODES[data] if 0 <= data <= 9 else "予約／無効"
                self.mode_text.set(f"SW7 {data} · {name}")
                self.controls()
            elif event == "status":
                info, count = data
                self.calibration_state = info.get("cal")
                self.manual_status = info.get("manual")
                self.manual_limit_supported = "limit" in info and "accel" in info
                self.manual_yaw = math.degrees(int(info.get("yaw", "0")) * .001)
                reason = MANUAL_REASONS.get(info.get("reason"))
                if self.manual_enable.get() and (self.manual_status not in ("READY", "ACTIVE") or not self.manual_limit_supported):
                    self.clear_manual_permission(reason or "Mainが駆動許可待ち／駆動中の状態を解除")
                    self.refresh()
                suffix = ""
                if self.previous_command_mode == MANUAL_MODE:
                    state = {"WAIT": "待機", "READY": "駆動許可待ち", "ACTIVE": "駆動中"}.get(self.manual_status, "FW未対応")
                    if not self.manual_limit_supported:
                        state = "速度・加速度上限対応FWが必要"
                    elif self.manual_status == "WAIT" and reason:
                        state = f"{state}（{reason}）"
                    suffix = f" · 手動 {state} · 姿勢 {self.manual_yaw:+.1f}°"
                self.input_status.set(f"入力元 {info['src']} · RTT {info['hz']} Hz / CM4 {info['cm4']} Hz · 送信 {count}{suffix}")
                self.controls()
            elif event == "button_rejected":
                self.release_remote()
                self.write_log("REJECT btn · SW7や物理ボタンの状態を確認してください")
            elif event == "command":
                self.write_log(data)
            elif event == "calibration_start":
                self.write_log("操舵初期校正中" if data else "操舵初期校正を拒否 · SW7・停止状態・CAN帰還を確認")
                if not data:
                    self.calibrating = False
                    self.refresh()
                    self.controls()
            elif event == "calibration_end":
                self.calibrating = False
                message = {"DONE": "完了", "STOPPED": "中止", "TIMEOUT": "タイムアウト"}.get(data, data)
                self.write_log(f"操舵初期校正 · {message}")
                self.refresh()
                self.controls()
            elif event == "manual_expired":
                if self.previous_command_mode == MANUAL_MODE:
                    self.set_stream(False, "GUI応答の途絶")
                self.write_log("GUI応答が途絶したため手動指令を停止")
            elif event == "sent":
                self.last_sent.set(f"直近受理 {data}")
            elif event == "button":
                self.write_log("ボタン操作を解除" if data is None else f"OK btn · 0x{data:02X}")
            elif event in ("error", "closed"):
                self.write_log(data or "RTTを切断")
                self.disconnect(error=True)
        self.poll_gamepad()
        if self.client:
            self.client.gui_keepalive()
        self.root.after(30, self.poll)

    def close(self):
        if self.imu_plot is not None:
            self.imu_plot.close()
        if self.mouse_plot is not None:
            self.mouse_plot.close()
        if self.wheel_plot is not None:
            self.wheel_plot.close()
        self.disconnect()
        if self.gamepad_device:
            self.gamepad_device.close()
        if self.retiring:
            self.retiring.thread.join(timeout=.15)
        self.root.destroy()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--programmer", help="STM32_Programmer_CLIの実行ファイル")
    parser.add_argument("--openocd", help="OpenOCDの実行ファイル")
    args = parser.parse_args()
    root = tk.Tk()
    Console(root, args.programmer, args.openocd)
    root.mainloop()


if __name__ == "__main__":
    main()
