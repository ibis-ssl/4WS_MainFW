"""4WS共通64バイト指令の生成と、OpenOCD RTT TCPの送受信を担当する。"""

from collections import deque
from dataclasses import dataclass
import math
from queue import SimpleQueue
import select
import socket
import struct
import threading
import time

MANUAL_MODE = 6
MAX_TRANSLATION = 5.0
DEFAULT_MANUAL_LIMIT = .10
MIN_MANUAL_LIMIT = .01
MAX_OMEGA = 10.0
DEFAULT_MANUAL_ACCEL = 5.0
MIN_MANUAL_ACCEL = .1
MAX_MANUAL_ACCEL = 20.0
MANUAL_GUI_TIMEOUT = .15


def limit_translation(vx, vy, limit=MAX_TRANSLATION):
    magnitude = math.hypot(vx, vy)
    if magnitude > limit:
        scale = limit / magnitude
        return vx * scale, vy * scale
    return vx, vy


@dataclass(frozen=True)
class Command:
    mode: int = 3
    speed: float = 0
    direction: float = 0
    heading: float = 0
    wheels: tuple = ((0, 0),) * 4
    vision: bool = True
    stop: bool = True
    vision_x: float = 0
    vision_y: float = 0
    vision_yaw: float = 0
    vision_age: int = 0
    dribble: int = 0
    kick: int = 0
    vx: float = 0
    vy: float = 0
    omega: float = 0
    world: bool = False
    use_heading: bool = False
    manual_limit: float = DEFAULT_MANUAL_LIMIT
    manual_accel: float = DEFAULT_MANUAL_ACCEL
    manual_ff: bool = True

    def packet(self):
        data = bytearray(64)
        data[0], data[23] = 0xFE, self.mode

        def word(offset, value, limit):
            if not math.isfinite(value) or not -limit <= value <= limit:
                raise ValueError(f"指令値が範囲外です（byte {offset}）")
            struct.pack_into(">H", data, offset, min(65534, int(value * 32767 / limit + 32767)))

        def angle(degrees):
            return (degrees + 180) % 360 - 180

        def speed(offset, value, minimum):
            if not math.isfinite(value) or not minimum <= value <= 5:
                raise ValueError("速度の上限は5 m/sです")
            struct.pack_into(">H", data, offset, round(value * 1000) + 32767)

        for offset in (12, 14, 16, 32, 34, 36):
            word(offset, 0, 32.767)
        word(2, self.vision_x, 32.767)
        word(4, self.vision_y, 32.767)
        word(6, angle(self.vision_yaw), 180)
        word(8, angle(self.heading), 180)
        if not (0 <= self.kick <= 100 and 0 <= self.dribble <= 100 and 0 <= self.vision_age <= 65535):
            raise ValueError("補機またはVisionの値が範囲外です")
        data[10], data[11] = self.kick // 5, self.dribble // 5
        struct.pack_into(">H", data, 20, self.vision_age)
        data[22] = int(self.vision) | (8 if self.stop else 0)
        if self.mode == 3:
            speed(24, self.speed, 0)
            if not -360 <= self.direction <= 360:
                raise ValueError("進行方向は±360°以内です")
            word(26, math.radians(self.direction), 32.767)
        elif self.mode == 5 and len(self.wheels) == 4:
            for i, (velocity, steer) in enumerate(self.wheels):
                speed(24 + 4*i, velocity, -5)
                word(26 + 4*i, steer, 1800)
        elif self.mode == MANUAL_MODE:
            magnitude = math.hypot(self.vx, self.vy)
            if (not math.isfinite(magnitude) or magnitude > MAX_TRANSLATION + 1e-9 or
                    not math.isfinite(self.omega) or abs(self.omega) > MAX_OMEGA or self.kick or self.dribble):
                raise ValueError("手動指令の並進・旋回または補機出力が範囲外です")
            if not MIN_MANUAL_LIMIT <= self.manual_limit <= MAX_TRANSLATION:
                raise ValueError("手動操作の速度上限は0.01～5.00 m/sです")
            if not MIN_MANUAL_ACCEL <= self.manual_accel <= MAX_MANUAL_ACCEL:
                raise ValueError(f"手動操作の加速度上限は{MIN_MANUAL_ACCEL:.1f}～{MAX_MANUAL_ACCEL:.1f} m/s²です")
            vx, vy = round(self.vx * 1000), round(self.vy * 1000)
            if vx * vx + vy * vy > 25_000_000:
                vx, vy = math.trunc(self.vx * 1000), math.trunc(self.vy * 1000)
            struct.pack_into(">3H", data, 24, vx + 32767, vy + 32767, round(self.omega * 1000) + 32767)
            data[30] = int(self.world) | (2 if self.use_heading else 0)
            struct.pack_into(">H", data, 38, round(self.manual_limit * 1000))
            struct.pack_into(">H", data, 40, round(self.manual_accel * 1000))
            data[42] = int(not self.manual_ff)
        else:
            raise ValueError("コマンド種別が未対応です")
        return bytes(data)


@dataclass(frozen=True)
class Transmission:
    packet: bytes = b""
    rate: int = 50
    streaming: bool = False
    once: int = 0
    buttons: bool = False
    key: int = 0
    summary: str = ""
    calibration: bool = False


class RttClient:
    """最新の入力だけを保持し、未応答の送信を最大4行に制限する。"""

    def __init__(self, host=None, port=None, *, connector=None):
        self.connector = connector or (lambda _: socket.create_connection((host, port), timeout=1))
        self.events = SimpleQueue()
        self.state = Transmission()
        self.gui_at = time.monotonic()
        self.lock = threading.Lock()
        self.closing = threading.Event()
        self.thread = threading.Thread(target=self.run, name="Main RTT", daemon=False)
        self.thread.start()

    def update(self, state):
        if not 50 <= state.rate <= 200:
            raise ValueError("RTT送信レートは50～200 Hzです")
        with self.lock:
            self.state = state
            self.gui_at = time.monotonic()

    def gui_keepalive(self):
        with self.lock:
            self.gui_at = time.monotonic()

    def close(self):
        self.closing.set()

    def run(self):
        try:
            with self.connector(self.closing) as link:
                link.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                link.settimeout(.05)
                self.exchange(link)
        except (OSError, ValueError, KeyError) as error:
            if not self.closing.is_set():
                self.events.put(("error", str(error)))
        finally:
            self.events.put(("closed", None))

    def exchange(self, link):
        pending = deque()
        incoming = bytearray()
        last_status = last_button = last_cmd = float("-inf")
        sw = None
        previous_key = None
        button_open = False
        neutral_seen = False
        needs_release = False
        counter = once = sent = 0
        active = False
        last_summary = None
        last_key_ack = None
        manual_stalled = False
        calibration_attempted = calibration_running = False
        last_calibration_keep = float("-inf")

        def send(kind, line, now, detail=None):
            link.sendall(line + b"\n")
            pending.append((kind, now, detail))

        try:
            while not self.closing.is_set():
                now = time.monotonic()
                if pending and now - pending[0][1] > (.35 if active else 2):
                    kind, written_at, _ = pending[0]
                    raise TimeoutError(f"Mainからの応答が途絶しました（{kind}、{now - written_at:.3f} s、未応答{len(pending)}件）")
                with self.lock:
                    state, gui_at = self.state, self.gui_at
                manual_live = (bool(state.packet) and state.packet[23] == MANUAL_MODE and
                               (state.packet[22] & 8) == 0)
                if not manual_live:
                    manual_stalled = False
                elif not manual_stalled and now - gui_at >= MANUAL_GUI_TIMEOUT:
                    # UI停止時は非ゼロ指令を再送しない。UIの再開後も明示的な停止を待つ。
                    manual_stalled = True
                    self.events.put(("manual_expired", None))
                if not state.key:
                    needs_release = False
                wants_calibration = state.calibration and now - gui_at < MANUAL_GUI_TIMEOUT
                if not state.calibration and not calibration_running and not any(
                        kind == "cal-init" for kind, _, _ in pending):
                    calibration_attempted = False
                if sw is not None and len(pending) < 4:
                    if button_open and not state.buttons:
                        send("off", b"btn off", now)
                        button_open = neutral_seen = False
                    elif state.buttons and not state.calibration and 0 <= sw <= 9 and not any(kind == "button" for kind, _, _ in pending):
                        key = state.key if neutral_seen and not needs_release else 0
                        if key != previous_key or now - last_button >= .04:
                            send("button", f"btn {sw} {key:02X}".encode(), now, key)
                            last_button, previous_key, button_open = now, key, True
                    if len(pending) < 4 and calibration_running and not wants_calibration:
                        send("cal-stop", b"stop", now)
                        calibration_running = False
                    elif wants_calibration and not calibration_attempted and not pending and 0 <= sw <= 3:
                        send("cal-init", b"init", now)
                        calibration_attempted = True
                        last_calibration_keep = now
                    elif (len(pending) < 4 and calibration_running and now - last_calibration_keep >= .10
                          and not any(kind == "cal-keep" for kind, _, _ in pending)):
                        send("cal-keep", b"init_keep", now)
                        last_calibration_keep = now
                    if (len(pending) < 4 and not state.calibration and not calibration_running
                        and not any(kind in ("cal-init", "cal-stop") for kind, _, _ in pending)
                        and not manual_stalled and state.packet and (state.once != once or
                            (state.streaming and now - last_cmd >= 1 / state.rate))):
                        packet = bytearray(state.packet)
                        packet[1] = counter
                        counter = (counter + 1) % 201
                        send("cmd", b"cmd " + packet.hex().encode(), now, (state.once != once, state.summary))
                        last_cmd, once = now, state.once
                        sent += 1
                if len(pending) < 4 and now - last_status >= .2 and not any(kind == "status" for kind, _, _ in pending):
                    send("status", b"input_status", now)
                    last_status = now

                wait = .004
                if state.streaming and not manual_stalled and last_cmd != float("-inf") and len(pending) < 4:
                    wait = min(wait, max(0, last_cmd + 1 / state.rate - time.monotonic()))
                if not select.select([link], [], [], wait)[0]:
                    continue
                chunk = link.recv(4096)
                if not chunk:
                    raise ConnectionError("RTTが切断されました")
                incoming.extend(chunk)
                while b"\n" in incoming:
                    end = incoming.index(10)
                    line = bytes(incoming[:end]).decode("ascii", errors="replace").strip()
                    del incoming[:end + 1]
                    if not pending:
                        raise ConnectionError("RTTに予期しない応答がありました。TCP接続は1個だけ使用してください")
                    kind, _, detail = pending.popleft()
                    if kind == "status" and line.startswith("INPUT "):
                        status = dict(pair.split("=", 1) for pair in line[6:].split())
                        new_sw = int(status["sw"])
                        if sw != new_sw:
                            sw, neutral_seen, previous_key = new_sw, False, None
                            needs_release = bool(state.key)
                            self.events.put(("mode", sw))
                        if not active:
                            active = True
                            self.events.put(("connected", None))
                        self.events.put(("status", (status, sent)))
                        if calibration_running and status.get("cal") not in (None, "RUNNING"):
                            calibration_running = False
                            self.events.put(("calibration_end", status["cal"]))
                    elif kind in ("button", "off") and line in ("OK btn", "REJECT btn"):
                        if line == "OK btn" and detail != last_key_ack:
                            self.events.put(("button", detail))
                            last_key_ack = detail
                        if kind == "button" and detail == 0 and line == "OK btn":
                            neutral_seen = True
                        if line == "REJECT btn":
                            neutral_seen = False
                            if detail:
                                needs_release = True
                                self.events.put(("button_rejected", None))
                    elif kind == "cal-init" and line in ("OK init", "REJECT init"):
                        calibration_running = line == "OK init"
                        self.events.put(("calibration_start", calibration_running))
                    elif kind == "cal-keep" and line == "OK init_keep":
                        pass
                    elif kind == "cal-stop" and line == "OK stop":
                        self.events.put(("calibration_end", "STOPPED"))
                    elif kind == "cmd" and line in ("OK cmd", "REJECT cmd"):
                        single, summary = detail
                        if line == "OK cmd" and summary != last_summary:
                            self.events.put(("sent", summary))
                            last_summary = summary
                        if single or line != "OK cmd":
                            self.events.put(("command", line))
                        if line != "OK cmd":
                            raise ValueError("Mainが上位指令を拒否しました")
                    else:
                        raise ValueError(f"RTT応答形式が一致しません: {line}")
                if len(incoming) > 1024:
                    raise ValueError("RTT応答が長すぎます")
        finally:
            if calibration_running or any(kind == "cal-init" for kind, _, _ in pending):
                try:
                    link.sendall(b"stop\n")
                except OSError:
                    pass
            if button_open:
                try:
                    link.sendall(b"btn off\n")
                except OSError:
                    pass
