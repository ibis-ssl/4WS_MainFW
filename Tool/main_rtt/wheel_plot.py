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
from .measurement_log import measurement_csv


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
    def __init__(self, parent):
        self.frame = ttk.Frame(parent)
        self.points = deque(maxlen=1000)
        self.lock = Lock()
        self.finished = Event()
        self.worker = None
        self.last_drawn = None
        self.message = "全輪の操舵校正後に、表示を開始してください"

        bar = ttk.Frame(self.frame, padding=10)
        bar.pack(fill="x")
        self.status = tk.StringVar(master=self.frame)
        ttk.Label(bar, textvariable=self.status).pack(side="left")

        pane = ttk.LabelFrame(self.frame, text="車輪回転数からの推定加速度 [m/s²]", padding=5)
        pane.pack(fill="both", expand=True, padx=10, pady=(0, 8))
        legend = ttk.Frame(pane)
        legend.pack(fill="x")
        for label, color in zip(("前後（前＋）", "左右（左＋）"), COLORS):
            ttk.Label(legend, text=label, foreground=color).pack(side="left", padx=5)
        ttk.Label(legend, text=f"ローパス {FILTER_HZ} Hz").pack(side="right", padx=5)
        self.canvas = tk.Canvas(pane, background="#fbfcfe", highlightthickness=0)
        self.canvas.pack(fill="both", expand=True)
        self.canvas.bind("<Configure>", self.resize)

    def resize(self, _event):
        self.last_drawn = None

    def start(self, path):
        with self.lock:
            self.points.clear()
            self.message = "車輪RTTに接続中"
        self.last_drawn = None
        self.finished.clear()
        self.worker = Thread(target=self.receive, args=(path,))
        self.worker.start()
        return True

    def stop(self):
        self.finished.set()

    def receive(self, path):
        wheel = WheelAcceleration()
        origin = None
        message = "表示停止"
        try:
            fields = ("main_ms", "valid", "vx_m_s", "vy_m_s", "yaw_rad_s", "elapsed_s", "ax_m_s2", "ay_m_s2")
            with (measurement_csv(path, fields) as write,
                  socket.create_connection(("127.0.0.1", WHEEL_PORT), timeout=1.0) as link,
                  closing(samples(link, self.finished.is_set, decode_wheel, sensor="車輪")) as stream):
                for timestamp, valid, vx, vy, yaw in stream:
                    if origin is None:
                        origin = timestamp
                    elapsed = (timestamp - origin) & 0xffffffff
                    if elapsed >= 0x80000000:
                        raise RuntimeError("Mainの時刻が戻りました")
                    result = wheel.update(timestamp, valid, vx, vy, yaw)
                    write((timestamp, valid, vx if valid else None, vy if valid else None, yaw if valid else None,
                           elapsed * .001, *(result or (None, None))))
                    with self.lock:
                        self.points.append((elapsed * .001, result))
                        self.message = "測定中" if valid else "車輪帰還・操舵校正待ち"
        except (OSError, RuntimeError) as error:
            message = f"表示停止 · {error}"
        finally:
            with self.lock:
                self.message = message

    def refresh(self):
        with self.lock:
            end = self.points[-1][0] if self.points else 0.0
            points = tuple(self.points) if end != self.last_drawn else None
            self.status.set(self.message)
        if points is not None:
            self.last_drawn = end
            draw_plot(self.canvas, points, end)
