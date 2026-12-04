"""RTT ch1からIMUを取得し、機体重心の水平加速度を表示するTkウィンドウ。"""

from collections import deque
from contextlib import closing
import math
import socket
from threading import Event, Lock, Thread
import time
import tkinter as tk
from tkinter import ttk

from .imu_estimate import (AXES, HORIZONTAL_CUTOFF_HZ, SAMPLE_PERIOD, HorizontalLowPass,
                           ImuEstimate, sensor_to_body)
from .imu_transport import IMU_PORT, samples


HISTORY_SECONDS = 8
PLOT_LIMIT_MPS2 = 20
COLORS = ("#bc4938", "#168068")


class ImuPlot:
    def __init__(self, root, on_close):
        self.window = tk.Toplevel(root)
        self.window.title("4WS · IMU計測")
        self.window.geometry("875x460")
        self.window.minsize(650, 335)
        self.on_close = on_close
        self.window.protocol("WM_DELETE_WINDOW", self.close)
        self.points = deque(maxlen=4250)
        self.lock = Lock()
        self.finished = Event()
        self.recalibration = Event()
        self.worker = None
        self.message = "機体を静止させて、表示を開始してください"
        self.missing = self.errors = 0
        self.last_drawn = None

        controls = ttk.Frame(self.window, padding=(12, 8))
        controls.pack(fill="x")
        self.start_button = ttk.Button(controls, text="表示開始", command=self.start)
        self.start_button.pack(side="left", padx=(0, 4))
        self.stop_button = ttk.Button(controls, text="表示停止", command=self.stop)
        self.stop_button.pack(side="left", padx=(0, 4))
        self.cal_button = ttk.Button(controls, text="静止再校正", command=self.recalibration.set)
        self.cal_button.pack(side="left", padx=(0, 14))
        ttk.Label(controls, text="対応するセンサー軸").pack(side="left")
        self.axis_boxes = []
        for label, axis in zip(("前", "左", "上"), ("+X", "+Y", "+Z")):
            ttk.Label(controls, text=label).pack(side="left", padx=(7, 2))
            box = ttk.Combobox(controls, values=AXES, width=4, state="readonly")
            box.set(axis)
            box.pack(side="left")
            self.axis_boxes.append(box)

        info = ttk.Frame(self.window, padding=(12, 0, 12, 5))
        info.pack(fill="x")
        self.status = tk.StringVar(master=self.window)
        ttk.Label(info, textvariable=self.status).pack(side="left")
        ttk.Label(info, text="重心 → IMU  前50 / 左55 / 上60 mm").pack(side="right")
        pane = ttk.LabelFrame(self.window, text="機体重心の水平加速度 [m/s²]", padding=(4, 1))
        pane.pack(fill="both", expand=True, padx=12, pady=(0, 8))
        legend = ttk.Frame(pane)
        legend.pack(fill="x", padx=6)
        ttk.Label(legend, text=f"ローパス {HORIZONTAL_CUTOFF_HZ} Hz").pack(side="left", padx=6)
        for label, color in reversed(tuple(zip(("前後（前＋）", "左右（左＋）"), COLORS))):
            ttk.Label(legend, text=label, foreground=color, padding=(6, 0)).pack(side="right")
        self.canvas = tk.Canvas(pane, background="#fbfcfe", highlightthickness=0)
        self.canvas.pack(fill="both", expand=True)
        self.canvas.bind("<Configure>", lambda _: self.invalidate_plot())
        self.update_display()

    def invalidate_plot(self):
        self.last_drawn = None

    def start(self):
        if self.worker is not None and self.worker.is_alive():
            return
        try:
            basis = sensor_to_body(tuple(box.get() for box in self.axis_boxes))
        except ValueError as error:
            self.message = str(error)
            return
        self.finished.clear()
        self.recalibration.clear()
        with self.lock:
            self.points.clear()
            self.missing = self.errors = 0
            self.message = "IMU RTTに接続中"
        self.worker = Thread(target=self.receive, args=(basis,), daemon=True)
        self.worker.start()
        self.invalidate_plot()

    def stop(self):
        self.finished.set()

    def receive(self, basis):
        estimator = ImuEstimate(basis)
        low_pass = HorizontalLowPass()
        previous = None
        elapsed = 0.0
        missing = 0
        batch = []
        publish_at = time.monotonic()
        message = "表示停止"
        try:
            with (socket.create_connection(("127.0.0.1", IMU_PORT), timeout=1.0) as link,
                  closing(samples(link, self.finished.is_set)) as stream):
                for row in stream:
                    sequence, main_ms, errors = row[:3]
                    if self.recalibration.is_set():
                        self.recalibration.clear()
                        estimator.recalibrate()
                    if previous is not None:
                        step = (sequence - previous[0]) & 0xffffffff
                        if step == 0 or step > 0x7fffffff:
                            raise RuntimeError("Mainの再起動を検出しました")
                        missing += step - 1
                        interval = step * SAMPLE_PERIOD
                        if step != 1 or errors != previous[1]:
                            estimator.invalidate("サンプル欠落またはIMU異常 · 静止再校正が必要")
                            main_interval = (main_ms - previous[2]) & 0xffffffff
                            if main_interval < 0x80000000:
                                interval = max(interval, main_interval * .001)
                        elapsed += interval
                    previous = sequence, errors, main_ms
                    raw_accel, raw_gyro = row[3:6], row[6:9]
                    estimate = estimator.update(row[11:14], row[14:17],
                                                accel_clipped=max(map(abs, raw_accel)) >= 32767,
                                                gyro_clipped=max(map(abs, raw_gyro)) >= 32767)
                    horizontal = estimate.horizontal_acceleration() if estimate else None
                    batch.append((elapsed, low_pass.update(horizontal)))
                    now = time.monotonic()
                    if now >= publish_at:
                        with self.lock:
                            self.points.extend(batch)
                            self.message, self.missing, self.errors = estimator.message, missing, errors
                        batch.clear()
                        publish_at = now + .04
        except (OSError, RuntimeError) as error:
            message = f"IMU表示停止 · {error}"
        finally:
            with self.lock:
                self.points.extend(batch)
                self.message = message

    def update_display(self):
        active = self.worker is not None and self.worker.is_alive()
        self.start_button.configure(state="disabled" if active else "normal")
        for button in (self.stop_button, self.cal_button):
            button.configure(state="normal" if active else "disabled")
        for box in self.axis_boxes:
            box.configure(state="disabled" if active else "readonly")
        with self.lock:
            end = self.points[-1][0] if self.points else 0
            points = tuple(self.points) if self.last_drawn != end else None
            self.status.set(f"{self.message}   連番欠落 {self.missing} / IMU異常累計 {self.errors}")
        if points is not None:
            self.last_drawn = end
            draw_plot(self.canvas, points, end)
        self.update_job = self.window.after(125, self.update_display)

    def close(self):
        self.stop()
        self.window.after_cancel(self.update_job)
        self.window.destroy()
        self.on_close()


def draw_plot(canvas, points, end, *, limit=PLOT_LIMIT_MPS2, overlay=(), overlay_colors=()):
    canvas.delete("all")
    width, height = canvas.winfo_width(), canvas.winfo_height()
    if width < 100 or height < 45:
        return
    left, top, right, bottom = 49, 9, width - 10, height - 20
    right_time = max(HISTORY_SECONDS, end)
    start = right_time - HISTORY_SECONDS
    series = [(at, values) for at, values in points if at >= start]
    if limit is None:
        peak = max((abs(v) for _, values in series if values is not None for v in values), default=0)
        limit = max(.01, peak * 1.08)
    for fraction in (-1, -.5, 0, .5, 1):
        y = top + (1 - fraction) * (bottom - top) / 2
        canvas.create_line(left, y, right, y, fill="#c3cfda" if not fraction else "#e3eaf0")
        canvas.create_text(left - 6, y, anchor="e", text=f"{fraction * limit:.3g}", fill="#526579")
    for mark in range(math.ceil(start), math.floor(right_time) + 1, 2):
        x = left + (mark - start) * (right - left) / HISTORY_SECONDS
        canvas.create_line(x, top, x, bottom, fill="#e3eaf0")
        canvas.create_text(x, bottom + 10, text=f"{mark} s", fill="#526579")

    draw_curves(canvas, series, COLORS, start, limit, (left, top, right, bottom))
    draw_curves(canvas, [(at, values) for at, values in overlay if at >= start], overlay_colors,
                start, limit, (left, top, right, bottom), dash=(5, 3))


def draw_curves(canvas, series, colors, start, limit, bounds, dash=()):
    # 保持したデータから、表示幅に合わせて各区間の最小・最大を残す。
    left, top, right, bottom = bounds
    stride = max(1, len(series) // 220)
    for axis, color in enumerate(colors):
        path = []
        for offset in range(0, len(series), stride):
            group = [(t, values[axis]) for t, values in series[offset:offset + stride] if values is not None]
            if not group:
                if len(path) >= 4:
                    canvas.create_line(*path, fill=color, width=1.2, dash=dash)
                path.clear()
                continue
            extremes = (min(group, key=lambda p: p[1]), max(group, key=lambda p: p[1])) if len(group) > 1 else group
            for t, value in sorted(extremes):
                # 描画座標だけを縦軸の上下端に収める。
                fraction = max(-1.0, min(1.0, value / limit))
                path.extend((left + (t - start) * (right - left) / HISTORY_SECONDS,
                             top + (1 - fraction) * (bottom - top) / 2))
        if len(path) >= 4:
            canvas.create_line(*path, fill=color, width=1.2, dash=dash)
