"""専用RTT ch3から車輪速度推定を読み、前後・左右加速度を表示する。"""

from collections import deque
from contextlib import closing
import math
import socket
import struct
from threading import Event, Lock, Thread
import tkinter as tk
from tkinter import ttk

from .imu_plot import COLORS, draw_plot
from .imu_transport import frames, samples


WHEEL_PORT = 19033
WHEEL_FRAME = struct.Struct("<4sII3f")
FILTER_HZ = 10


def decode_wheel(buffer):
    return frames(buffer, WHEEL_FRAME, b"WHL1")


class WheelAcceleration:
    def __init__(self):
        self.timestamp = self.velocity = self.acceleration = None

    def update(self, timestamp, valid, vx, vy, yaw):
        interval_ms = None if self.timestamp is None else (timestamp - self.timestamp) & 0xffffffff
        self.timestamp = timestamp
        if not valid or interval_ms is None or not 0 < interval_ms < 200 or self.velocity is None:
            self.velocity, self.acceleration = ((vx, vy) if valid else None), None
            return None
        dt = interval_ms * .001
        gain = -math.expm1(-2 * math.pi * FILTER_HZ * dt)
        prev_x, prev_y = self.velocity
        x, y = prev_x + gain * (vx - prev_x), prev_y + gain * (vy - prev_y)
        # 回転する機体座標での速度差分に、座標系の回転分を加える。
        raw = ((x - prev_x) / dt - yaw * y, (y - prev_y) / dt + yaw * x)
        self.velocity = x, y
        self.acceleration = raw if self.acceleration is None else tuple(
            old + gain * (new - old) for old, new in zip(self.acceleration, raw))
        return self.acceleration


class WheelPlot:
    def __init__(self, root, on_close):
        self.window = tk.Toplevel(root)
        self.window.title("4WS · 車輪計測")
        self.window.geometry("800x420")
        self.window.minsize(520, 300)
        self.window.protocol("WM_DELETE_WINDOW", self.close)
        self.on_close = on_close
        self.points = deque(maxlen=1000)
        self.lock = Lock()
        self.finished = Event()
        self.worker = None
        self.last_drawn = None
        self.message = "全輪の操舵校正後に、表示を開始してください"

        bar = ttk.Frame(self.window, padding=10)
        bar.pack(fill="x")
        self.start_button = ttk.Button(bar, text="表示開始", command=self.start)
        self.start_button.pack(side="left")
        self.stop_button = ttk.Button(bar, text="表示停止", command=self.stop)
        self.stop_button.pack(side="left", padx=(5, 10))
        self.status = tk.StringVar(master=self.window)
        ttk.Label(bar, textvariable=self.status).pack(side="left")

        pane = ttk.LabelFrame(self.window, text="車輪回転数からの推定加速度 [m/s²]", padding=5)
        pane.pack(fill="both", expand=True, padx=10, pady=(0, 8))
        legend = ttk.Frame(pane)
        legend.pack(fill="x")
        for label, color in zip(("前後（前＋）", "左右（左＋）"), COLORS):
            ttk.Label(legend, text=label, foreground=color).pack(side="left", padx=5)
        ttk.Label(legend, text=f"ローパス {FILTER_HZ} Hz").pack(side="right", padx=5)
        self.canvas = tk.Canvas(pane, background="#fbfcfe", highlightthickness=0)
        self.canvas.pack(fill="both", expand=True)
        self.canvas.bind("<Configure>", self.resize)
        self.refresh()

    def resize(self, _event):
        self.last_drawn = None

    def start(self):
        if self.worker and self.worker.is_alive():
            return
        with self.lock:
            self.points.clear()
            self.message = "車輪RTTに接続中"
        self.last_drawn = None
        self.finished.clear()
        self.worker = Thread(target=self.receive, daemon=True)
        self.worker.start()

    def stop(self):
        self.finished.set()

    def receive(self):
        wheel = WheelAcceleration()
        origin = None
        message = "表示停止"
        try:
            with (socket.create_connection(("127.0.0.1", WHEEL_PORT), timeout=1.0) as link,
                  closing(samples(link, self.finished.is_set, decode_wheel, sensor="車輪")) as stream):
                for timestamp, valid, vx, vy, yaw in stream:
                    if origin is None:
                        origin = timestamp
                    elapsed = (timestamp - origin) & 0xffffffff
                    if elapsed >= 0x80000000:
                        raise RuntimeError("Mainの時刻が戻りました")
                    result = wheel.update(timestamp, valid, vx, vy, yaw)
                    with self.lock:
                        self.points.append((elapsed * .001, result))
                        self.message = "測定中" if valid else "車輪帰還・操舵校正待ち"
        except (OSError, RuntimeError) as error:
            message = f"表示停止 · {error}"
        finally:
            with self.lock:
                self.message = message

    def refresh(self):
        active = self.worker is not None and self.worker.is_alive()
        self.start_button.configure(state="disabled" if active else "normal")
        self.stop_button.configure(state="normal" if active else "disabled")
        with self.lock:
            end = self.points[-1][0] if self.points else 0.0
            points = tuple(self.points) if end != self.last_drawn else None
            self.status.set(self.message)
        if points is not None:
            self.last_drawn = end
            draw_plot(self.canvas, points, end)
        self.update_job = self.window.after(125, self.refresh)

    def close(self):
        self.stop()
        self.window.after_cancel(self.update_job)
        self.window.destroy()
        self.on_close()
