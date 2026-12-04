"""RTT手動操作用のDualSense入力と、駆動許可の状態を管理する。"""

import argparse
from dataclasses import dataclass
import json
import math
import os
import time


@dataclass(frozen=True)
class Sample:
    left_x: int = 0
    left_y: int = 0
    right_x: int = 0
    right_y: int = 0
    r1: bool = False
    l1: bool = False
    cross: bool = False
    triangle: bool = False
    options: bool = False
    up: bool = False
    down: bool = False
    left: bool = False
    right: bool = False


@dataclass(frozen=True)
class Intent:
    vx: float = 0.0
    vy: float = 0.0
    yaw: float = 0.0
    enabled: bool = False
    toggle_frame: bool = False
    calibrate: bool = False


def stick(x, y):
    """円形の不感帯で中心の遊びを吸収し、不感帯の外を連続的に伸ばす。"""
    x, y = x / 32768.0, y / 32768.0
    radius = math.hypot(x, y)
    if radius <= .15:
        return 0.0, 0.0
    scale = (min(radius, 1.0) - .15) / (.85 * radius)
    return x * scale, y * scale


class PadControl:
    def __init__(self):
        self.reset()

    def reset(self):
        self.enabled = self.neutral_seen = False
        self.previous_r1 = self.previous_triangle = True
        self.options_since = None
        self.options_consumed = True

    def update(self, sample, *, can_drive, can_calibrate, now):
        if sample is None:
            self.reset()
            return Intent()
        left, forward = stick(-sample.left_x, -sample.left_y)
        yaw, _ = stick(-sample.right_x, 0)
        dpad = (sample.up, sample.down, sample.left, sample.right)
        neutral = not (left or forward or any(stick(sample.right_x, sample.right_y)) or any(dpad))
        if any(dpad):
            # 十字キーが押されている間は、単独入力の方向にだけ並進する。
            left = forward = yaw = 0.0
            if sum(dpad) == 1:
                forward = float(sample.up) - float(sample.down)
                left = float(sample.left) - float(sample.right)
        if not can_drive or sample.cross:
            self.enabled = self.neutral_seen = False
        elif not sample.r1:
            self.enabled = False
            self.neutral_seen = neutral
        elif not self.previous_r1:
            self.enabled = self.neutral_seen and neutral
            self.neutral_seen = False
        self.previous_r1 = sample.r1

        idle = not sample.r1 and neutral and not sample.cross
        toggle = idle and sample.triangle and not self.previous_triangle
        self.previous_triangle = sample.triangle
        if not sample.options:
            self.options_consumed = False
        if not (sample.options and idle and can_calibrate) or self.options_consumed:
            self.options_since = None
        elif self.options_since is None:
            self.options_since = now
        calibrate = self.options_since is not None and now - self.options_since >= 1.0
        if calibrate:
            self.options_consumed = True

        scale = (.25 if sample.l1 else 1.0) if self.enabled else 0.0
        return Intent(forward * scale, left * scale, yaw * scale, self.enabled, toggle, calibrate)


class DualSense:
    """SDLの標準マッピングで物理ボタンとスティックを読み取る。"""

    def __init__(self):
        os.environ.setdefault("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1")
        os.environ.setdefault("PYGAME_HIDE_SUPPORT_PROMPT", "1")
        import pygame
        from pygame._sdl2 import controller

        self.pygame, self.controller = pygame, controller
        pygame.display.init()
        controller.init()
        self.device = None
        self.name = None
        self.next_scan = 0.0

    def poll(self):
        p, api = self.pygame, self.controller
        try:
            p.event.clear()
            if self.device is not None and not self.device.attached():
                self.drop()
                return None
            if self.device is None:
                now = time.monotonic()
                if now < self.next_scan:
                    return None
                self.next_scan = now + .5
                matches = []
                for index in range(api.get_count()):
                    if api.is_controller(index):
                        candidate = api.Controller(index)
                        name = candidate.name or ""
                        if "dualsense" in name.lower() or "ps5" in name.lower():
                            matches.append(candidate)
                        else:
                            candidate.quit()
                if len(matches) != 1:
                    for candidate in matches:
                        candidate.quit()
                    return None
                self.device = matches[0]
                self.name = self.device.name
            device = self.device
            return Sample(device.get_axis(p.CONTROLLER_AXIS_LEFTX), device.get_axis(p.CONTROLLER_AXIS_LEFTY),
                          device.get_axis(p.CONTROLLER_AXIS_RIGHTX), device.get_axis(p.CONTROLLER_AXIS_RIGHTY),
                          device.get_button(p.CONTROLLER_BUTTON_RIGHTSHOULDER),
                          device.get_button(p.CONTROLLER_BUTTON_LEFTSHOULDER), device.get_button(p.CONTROLLER_BUTTON_A),
                          device.get_button(p.CONTROLLER_BUTTON_Y), device.get_button(p.CONTROLLER_BUTTON_START),
                          up=bool(device.get_button(p.CONTROLLER_BUTTON_DPAD_UP)),
                          down=bool(device.get_button(p.CONTROLLER_BUTTON_DPAD_DOWN)),
                          left=bool(device.get_button(p.CONTROLLER_BUTTON_DPAD_LEFT)),
                          right=bool(device.get_button(p.CONTROLLER_BUTTON_DPAD_RIGHT)))
        except p.error:
            self.drop()
            return None

    def drop(self):
        device, self.device, self.name = self.device, None, None
        if device is not None:
            device.quit()

    def close(self):
        self.drop()
        self.controller.quit()
        self.pygame.display.quit()


def main():
    parser = argparse.ArgumentParser(description="DualSenseの入力を読み取る。RTTには接続しない。")
    parser.add_argument("--seconds", type=float, default=3)
    args = parser.parse_args()
    if not math.isfinite(args.seconds) or args.seconds <= 0:
        parser.error("--secondsは正の有限値にしてください")
    try:
        device = DualSense()
    except ImportError:
        parser.error("プロジェクトのルートから uv run で起動してください")
    samples = []
    name = None
    try:
        end = time.monotonic() + args.seconds
        while time.monotonic() < end:
            sample = device.poll()
            if sample is not None:
                name = device.name
                samples.append(sample)
            time.sleep(.02)
    finally:
        device.close()
    print(json.dumps({"device": name, "samples": len(samples),
                      "ranges": {key: [min(values), max(values)] for key in Sample.__dataclass_fields__
                                 if (values := [getattr(sample, key) for sample in samples])}}, ensure_ascii=False))
    if not samples:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
