"""Mainの5方向ボタンと上位指令をTCP RTTチャネルから操作するTk GUI。"""

import argparse
from functools import partial
from queue import Empty, SimpleQueue
import subprocess
import threading
import time
import tkinter as tk
from tkinter import ttk

from .main_rtt_gui_transport import Command, RttClient, Transmission
from .stlink import list_probes, open_main_rtt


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


class Console:
    def __init__(self, root, programmer=None, openocd=None):
        self.root = root
        self.programmer, self.openocd = programmer, openocd
        self.probes = {}
        self.searching = False
        self.discovery_events = SimpleQueue()
        self.client = None
        self.retiring = None
        self.online = False
        self.mode = None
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
        self.command_mode = tk.StringVar(value="3 · 極座標速度")
        self.vision = tk.BooleanVar(value=True)
        self.stop_bit = tk.BooleanVar(value=True)
        self.details = tk.BooleanVar(value=False)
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
        ttk.Label(bar, textvariable=self.status).pack(side="left", padx=10)

        panes = ttk.Frame(window)
        panes.pack(fill="x")
        panes.columnconfigure(1, weight=1)
        left = ttk.LabelFrame(panes, text="5方向ボタン", padding=12)
        left.grid(row=0, column=0, sticky="nsew", padx=(0, 12))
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

        right = ttk.LabelFrame(panes, text="上位指令", padding=12)
        right.grid(row=0, column=1, sticky="nsew")
        ttk.Label(right, textvariable=self.input_status).pack(anchor="w")
        header = ttk.Frame(right)
        header.pack(fill="x")
        header.columnconfigure(0, weight=1)
        header.columnconfigure(1, weight=1)
        mode = ttk.Combobox(header, values=("3 · 極座標速度", "5 · 4輪速度・操舵角"),
                            textvariable=self.command_mode, state="readonly", width=19)
        mode.grid(row=0, column=0, sticky="ew", padx=(4, 10))
        mode.bind("<<ComboboxSelected>>", self.change_mode)
        self.slider(header, "rate", "連続送信レート", 50, 200, 1, 50, "Hz", 0, 1)

        self.settings = ttk.Frame(right)
        self.settings.pack(fill="x")
        self.settings.columnconfigure(0, weight=1)
        self.polar, self.wheels = ttk.Frame(self.settings), ttk.Frame(self.settings)
        for view in (self.polar, self.wheels):
            view.grid(row=0, column=0, sticky="ew")
            for col in (0, 1):
                view.columnconfigure(col, weight=1, uniform="input")
        self.slider(self.polar, "speed", "並進速度", 0, 5, .001, 0, "m/s", 0, 0)
        self.slider(self.polar, "direction", "進行方向", -360, 360, .1, 0, "°", 0, 1)
        self.slider(self.polar, "heading", "機体目標方位", -360, 360, .1, 0, "°", 1, 0)
        for i in range(4):
            self.slider(self.wheels, f"v{i}", f"G{i} 周速度", -5, 5, .001, 0, "m/s", i, 0)
            self.slider(self.wheels, f"a{i}", f"G{i} 操舵角", -1800, 1800, .1, 0, "°", i, 1)

        flags = ttk.Frame(right)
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

        ttk.Scale(frame, from_=low, to=high, variable=value, command=changed).pack(fill="x")
        changed()

    def read(self, name):
        value, step = self.sliders[name]
        return round(value.get() / step) * step

    def change_mode(self, _=None):
        mode = int(self.command_mode.get()[0])
        (self.polar if mode == 3 else self.wheels).tkraise()
        (self.wheels if mode == 3 else self.polar).grid_remove()
        (self.polar if mode == 3 else self.wheels).grid()
        if not self.updating:
            self.refresh()

    def show_details(self):
        if self.details.get():
            self.common.pack(fill="x", before=self.send_bar)
        else:
            self.common.pack_forget()

    def refresh(self):
        mode = int(self.command_mode.get()[0])
        command = Command(mode=mode, speed=self.read("speed"), direction=self.read("direction"), heading=self.read("heading"),
            wheels=tuple((self.read(f"v{i}"), self.read(f"a{i}")) for i in range(4)), vision=self.vision.get(),
            stop=self.stop_bit.get(), vision_x=self.read("vision_x"), vision_y=self.read("vision_y"),
            vision_age=int(self.read("vision_age")), vision_yaw=self.read("vision_yaw"),
            dribble=int(self.read("dribble")), kick=int(self.read("kick")))
        if mode == 3:
            target = f"V {command.speed:.3f} m/s  DIR {command.direction:.1f}°  HEAD {command.heading:.1f}°"
        else:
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
                                            self.buttons_active, self.key, summary))

    def press(self, bit, pad):
        if self.online and self.mode is not None and 0 <= self.mode <= 9 and not self.key:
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
        if self.key:
            self.root.after_idle(self.release_if_unfocused)

    def release_if_unfocused(self):
        if self.key and self.root.focus_get() is None:
            self.release_remote()

    def set_stream(self, active):
        if not active or self.online:
            self.streaming = active
            self.refresh()
            self.controls()
            self.write_log("連続送信を開始" if active else "連続送信を停止")

    def send_once(self):
        if self.online:
            self.once += 1
            self.refresh()

    def controls(self):
        self.send_button.configure(state="normal" if self.online and not self.streaming else "disabled")
        self.stream_button.configure(state="normal" if self.online and not self.streaming else "disabled")
        self.stop_button.configure(state="normal" if self.streaming else "disabled")
        available = not (self.searching or self.retiring or self.client)
        self.probe_select.configure(state="readonly" if available and self.probes else "disabled")
        self.search_button.configure(state="normal" if available else "disabled")
        connect_allowed = self.client or (available and self.probe_text.get() in self.probes)
        self.connect_button.configure(text="切断" if self.client else "接続",
                                      state="normal" if connect_allowed else "disabled")
        allowed = self.online and self.mode is not None and 0 <= self.mode <= 9
        operations = OPERATIONS.get(0 if self.mode in (0, 1, 2) else 5 if self.mode == 6 else self.mode, {})
        for bit, (widget, arrow) in self.pad_buttons.items():
            widget.configure(text=f"{arrow}\n{operations.get(bit, '—')}", state="normal" if allowed else "disabled")

    def discover(self):
        if self.searching or self.client or self.retiring:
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
        if self.retiring or self.searching:
            return
        if self.client:
            self.disconnect()
            return
        probe = self.probes.get(self.probe_text.get())
        if probe is None:
            return
        self.once = 0
        self.client = RttClient(connector=partial(open_main_rtt, probe.serial, openocd=self.openocd))
        self.status.set("接続確認中")
        self.refresh()
        self.controls()

    def disconnect(self, error=False):
        if self.client:
            self.client.close()
            self.retiring = self.client
        self.client = None
        self.mode = None
        self.online = self.streaming = False
        self.release_remote()
        self.status.set("接続エラー" if error else "未接続")
        self.mode_text.set("SW7 —")
        self.input_status.set("入力元 —")
        self.last_sent.set("直近受理 —")
        self.controls()

    def write_log(self, message):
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
                self.status.set("接続中")
                self.controls()
                self.write_log("Main RTTの応答を確認")
            elif event == "mode":
                self.mode = data
                self.release_remote()
                name = MODES[data] if 0 <= data <= 9 else "予約／無効"
                self.mode_text.set(f"SW7 {data} · {name}")
                self.controls()
            elif event == "status":
                info, count = data
                self.input_status.set(f"入力元 {info['src']} · RTT {info['hz']} Hz / CM4 {info['cm4']} Hz · 送信 {count}")
            elif event == "button_rejected":
                self.release_remote()
                self.write_log("REJECT btn · SW7や物理ボタンの状態を確認してください")
            elif event == "command":
                self.write_log(data)
            elif event == "sent":
                self.last_sent.set(f"直近受理 {data}")
            elif event == "button":
                self.write_log("ボタン操作を解除" if data is None else f"OK btn · 0x{data:02X}")
            elif event in ("error", "closed"):
                self.write_log(data or "RTTを切断")
                self.disconnect(error=event == "error")
        self.root.after(30, self.poll)

    def close(self):
        self.disconnect()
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
