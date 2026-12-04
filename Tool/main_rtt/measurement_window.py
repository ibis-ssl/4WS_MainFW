"""1つの計測セッションでIMU・マウス・車輪の表示とログを管理する。"""

from datetime import datetime
from pathlib import Path
from tempfile import mkdtemp
import tkinter as tk
from tkinter import ttk

from .imu_plot import ImuPlot
from .mouse_plot import MousePlot
from .wheel_plot import WheelPlot
from .stlink import ROOT


SOURCES = (("imu", "IMU", ImuPlot), ("mouse", "マウス", MousePlot), ("wheel", "車輪", WheelPlot))


class MeasurementWindow:
    def __init__(self, root, on_close, connected):
        self.window = tk.Toplevel(root)
        self.window.title("4WS · 計測")
        self.window.geometry("900x670")
        self.window.minsize(650, 465)
        self.window.protocol("WM_DELETE_WINDOW", self.close)
        self.on_close, self.connected = on_close, connected
        self.session = None
        self.pending = set()
        self.capturing = set()
        self.segments = {}

        bar = ttk.Frame(self.window, padding=10)
        bar.pack(fill="x")
        self.start_button = ttk.Button(bar, text="計測開始", command=self.start)
        self.start_button.pack(side="left")
        self.stop_button = ttk.Button(bar, text="計測停止", command=self.stop)
        self.stop_button.pack(side="left", padx=(5, 14))
        self.enabled = {}
        for key, label, _ in SOURCES:
            value = self.enabled[key] = tk.BooleanVar(master=self.window, value=True)
            ttk.Checkbutton(bar, text=label, variable=value, command=lambda key=key: self.toggle(key)).pack(
                side="left", padx=(0, 10))

        info = ttk.Frame(self.window, padding=(10, 0, 10, 6))
        info.pack(fill="x")
        ttk.Label(info, text="CSV保存先").pack(side="left", padx=(0, 6))
        self.location = tk.StringVar(master=self.window, value="計測開始時に作成")
        ttk.Entry(info, state="readonly", textvariable=self.location).pack(side="left", fill="x", expand=True)
        self.status = tk.StringVar(master=self.window)
        ttk.Label(self.window, textvariable=self.status, padding=(10, 0, 10, 5)).pack(anchor="w")

        tabs = ttk.Notebook(self.window)
        tabs.pack(fill="both", expand=True, padx=10, pady=(0, 8))
        self.plots = {}
        for key, label, factory in SOURCES:
            plot = self.plots[key] = factory(tabs)
            tabs.add(plot.frame, text=label)
        self.refresh()

    def start(self):
        if self.session is not None or not self.connected():
            return
        selected = {key for key, value in self.enabled.items() if value.get()}
        if not selected:
            return
        try:
            directory = ROOT / "build/hardware"
            directory.mkdir(parents=True, exist_ok=True)
            prefix = datetime.now().strftime("measurement-%Y%m%d-%H%M%S-")
            self.session = Path(mkdtemp(prefix=prefix, dir=directory))
        except OSError as error:
            self.status.set(f"保存先を作成できません · {error}")
            return
        self.location.set(str(self.session))
        self.status.set("計測中")
        self.segments.clear()
        self.pending.update(selected)

    def toggle(self, key):
        if self.session is None:
            return
        if self.enabled[key].get():
            self.pending.add(key)
            self.status.set("計測中")
        else:
            self.pending.discard(key)
            self.capturing.discard(key)
            self.plots[key].stop()
            if not any(value.get() for value in self.enabled.values()):
                self.status.set("計測対象の選択待ち")

    def stop(self):
        if self.session is not None:
            self.status.set("計測停止")
        self.session = None
        self.pending.clear()
        self.capturing.clear()
        for plot in self.plots.values():
            plot.stop()

    def refresh(self):
        if self.session is not None and not self.connected():
            self.stop()
        for key, label, _ in SOURCES:
            plot = self.plots[key]
            active = plot.worker is not None and plot.worker.is_alive()
            if not active and key in self.pending:
                self.pending.remove(key)
                number = self.segments.get(key, 0) + 1
                self.segments[key] = number
                suffix = f"-{number:02d}" if number > 1 else ""
                if plot.start(self.session / f"{key}{suffix}.csv"):
                    self.capturing.add(key)
                else:
                    self.enabled[key].set(False)
                    self.status.set(f"{label}を開始できません · タブで詳細を確認してください")
            elif not active and key in self.capturing:
                self.capturing.remove(key)
                self.enabled[key].set(False)
                self.status.set(f"{label}が停止しました · タブで詳細を確認してください")
            plot.refresh()

        can_start = self.session is None and self.connected() and any(v.get() for v in self.enabled.values())
        self.start_button.configure(state="normal" if can_start else "disabled")
        self.stop_button.configure(state="normal" if self.session is not None else "disabled")
        self.update_job = self.window.after(100, self.refresh)

    def close(self):
        self.stop()
        self.window.after_cancel(self.update_job)
        self.window.destroy()
        self.on_close()
