"""電源マウスの累積値をRTT ch2で取得し、変位・速度・加速度を表示する。"""

from collections import deque
from contextlib import closing
import math
import socket
import struct
from threading import Event, Lock, Thread
import tkinter as tk
from tkinter import ttk

from .imu_plot import COLORS, PLOT_LIMIT_MPS2, draw_plot
from .imu_transport import frames, samples


MOUSE_PORT = 19032
MOUSE_FRAME = struct.Struct("<4sIqqIHH")
DEFAULT_MM_PER_COUNT = 25.4 / 400
FILTER_HZ = 10


def decode_mouse(buffer):
    return frames(buffer, MOUSE_FRAME, b"MOU1")


class MouseMotion:
    def __init__(self, mm_per_count):
        self.metres_per_count = mm_per_count * .001
        self.origin = self.last = None
        self.velocity = self.accel = None
        self.elapsed = 0.0

    def update(self, x, y, received_ms):
        if self.origin is None:
            self.origin = (x, y)
        position = tuple((count - origin) * self.metres_per_count for count, origin in zip((x, y), self.origin))
        if self.last is not None:
            interval_ms = (received_ms - self.last[0]) & 0xffffffff
            if interval_ms >= 0x80000000:
                raise RuntimeError("マウスの受信時刻が戻りました")
            if interval_ms == 0:
                return None
            dt = interval_ms * .001
            self.elapsed += dt
            if interval_ms >= 200:
                self.velocity = self.accel = None
            else:
                rate = tuple((current - old) / dt for current, old in zip(position, self.last[1]))
                gain = -math.expm1(-2 * math.pi * FILTER_HZ * dt)
                if self.velocity is not None:
                    rate = tuple(old + gain * (new - old) for old, new in zip(self.velocity, rate))
                    accel = tuple((new - old) / dt for new, old in zip(rate, self.velocity))
                    self.accel = (accel if self.accel is None else
                                  tuple(old + gain * (new - old) for old, new in zip(self.accel, accel)))
                self.velocity = rate
        self.last = received_ms, position
        return self.elapsed, position, self.velocity, self.accel


class MousePlot:
    def __init__(self, root, on_close):
        self.window = tk.Toplevel(root)
        self.window.title("4WS · マウス計測")
        self.window.geometry("875x650")
        self.window.minsize(590, 430)
        self.window.protocol("WM_DELETE_WINDOW", self.close)
        self.on_close = on_close
        self.lock = Lock()
        self.finished = Event()
        self.worker = None
        self.points = deque(maxlen=1000)
        self.message = "表示開始で変位をゼロにします"
        self.last_drawn = None

        bar = ttk.Frame(self.window, padding=10)
        bar.pack(fill="x")
        self.start_button = ttk.Button(bar, text="表示開始", command=self.start)
        self.start_button.pack(side="left")
        self.stop_button = ttk.Button(bar, text="表示停止", command=self.stop)
        self.stop_button.pack(side="left", padx=(4, 12))
        ttk.Label(bar, text="距離換算 [mm/count]").pack(side="left")
        self.scale_text = tk.StringVar(master=self.window, value=f"{DEFAULT_MM_PER_COUNT:g}")
        self.scale_entry = ttk.Entry(bar, textvariable=self.scale_text, width=9)
        self.scale_entry.pack(side="left", padx=6)
        ttk.Label(bar, text="補正倍率").pack(side="left", padx=(6, 0))
        self.factor_text = tk.StringVar(master=self.window, value="1")
        self.factor_entry = ttk.Entry(bar, textvariable=self.factor_text, width=7)
        self.factor_entry.pack(side="left", padx=6)
        self.status = tk.StringVar(master=self.window)
        ttk.Label(self.window, textvariable=self.status, padding=(12, 0)).pack(anchor="w")
        legend = ttk.Frame(self.window, padding=(12, 2))
        legend.pack(fill="x")
        for name, color in zip(("マウス X", "マウス Y"), COLORS):
            ttk.Label(legend, text=name, foreground=color).pack(side="left", padx=(0, 12))
        ttk.Label(legend, text=f"速度・加速度のローパス {FILTER_HZ} Hz").pack(side="right")
        self.canvases = []
        for title in ("累積移動量 [m]", "速度 [m/s]", "加速度 [m/s²]"):
            pane = ttk.LabelFrame(self.window, text=title)
            pane.pack(fill="both", expand=True, padx=10, pady=(0, 5))
            canvas = tk.Canvas(pane, background="#fbfcfe", highlightthickness=0, height=65)
            canvas.pack(fill="both", expand=True)
            canvas.bind("<Configure>", self.resize)
            self.canvases.append(canvas)
        self.refresh()

    def resize(self, _event):
        self.last_drawn = None

    def start(self):
        if self.worker and self.worker.is_alive():
            return
        try:
            scale = float(self.scale_text.get())
            factor = float(self.factor_text.get())
            effective_scale = scale * factor
            if not all(math.isfinite(value) and value > 0 for value in (scale, factor, effective_scale)):
                raise ValueError
        except ValueError:
            self.message = "距離換算と補正倍率には、掛け合わせても正の有限値になる値を指定してください"
            return
        with self.lock:
            self.points.clear()
            self.message = "マウスRTTに接続中"
        self.last_drawn = None
        self.finished.clear()
        self.worker = Thread(target=self.receive, args=(effective_scale,), daemon=True)
        self.worker.start()

    def stop(self):
        self.finished.set()

    def receive(self, scale):
        motion = MouseMotion(scale)
        last_sequence, lost = None, 0
        message = "表示停止"
        try:
            with (socket.create_connection(("127.0.0.1", MOUSE_PORT), timeout=1.0) as link,
                  closing(samples(link, self.finished.is_set, decode_mouse, sensor="マウス")) as stream):
                for sequence, x, y, received_ms, quality, _ in stream:
                    if last_sequence is not None:
                        step = (sequence - last_sequence) & 0xffffffff
                        if not 0 < step < 0x80000000:
                            raise RuntimeError("Mainの再起動を検出しました")
                        lost += step - 1
                    last_sequence = sequence
                    point = motion.update(x, y, received_ms)
                    with self.lock:
                        if point is not None:
                            self.points.append(point)
                        self.message = f"計測中   品質 {quality} / RTT連番欠落 {lost}"
        except (OSError, RuntimeError) as error:
            message = f"表示停止 · {error}"
        finally:
            with self.lock:
                self.message = message

    def refresh(self):
        active = self.worker is not None and self.worker.is_alive()
        self.start_button.configure(state="disabled" if active else "normal")
        self.stop_button.configure(state="normal" if active else "disabled")
        self.scale_entry.configure(state="disabled" if active else "normal")
        self.factor_entry.configure(state="disabled" if active else "normal")
        with self.lock:
            end = self.points[-1][0] if self.points else 0.0
            points = tuple(self.points) if end != self.last_drawn else None
            self.status.set(self.message)
        if points is not None:
            self.last_drawn = end
            for column, canvas in enumerate(self.canvases, 1):
                draw_plot(canvas, [(p[0], p[column]) for p in points], end,
                          limit=PLOT_LIMIT_MPS2 if column == 3 else None)
        self.update_job = self.window.after(125, self.refresh)

    def close(self):
        self.stop()
        self.window.after_cancel(self.update_job)
        self.window.destroy()
        self.on_close()
