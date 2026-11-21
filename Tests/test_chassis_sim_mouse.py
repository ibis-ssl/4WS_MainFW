"""Tests for the chassis simulator mouse velocity pad."""

import math
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest


from chassis_sim.mouse_pad import VelocityPad, pointer_to_velocity  # noqa: E402


class PointerConversionTest(unittest.TestCase):
    def test_axes_and_diagonal_are_clamped_to_circle(self):
        self.assertEqual(pointer_to_velocity(50, 0, 50, 50, 50, 2), (2.0, 0.0))
        self.assertEqual(pointer_to_velocity(0, 50, 50, 50, 50, 2), (0.0, 2.0))

        vx, vy = pointer_to_velocity(100, 0, 50, 50, 50, 3)
        self.assertAlmostEqual(math.hypot(vx, vy), 3.0)
        self.assertAlmostEqual(vx, 3.0 / math.sqrt(2.0))
        self.assertAlmostEqual(vy, -3.0 / math.sqrt(2.0))

    def test_invalid_limits_are_rejected(self):
        for value in (0, -1, math.inf, math.nan, "bad"):
            with self.subTest(value=value):
                with self.assertRaises(ValueError):
                    pointer_to_velocity(0, 0, 0, 0, 10, value)


class VelocityPadTest(unittest.TestCase):
    def setUp(self):
        try:
            import tkinter as tk

            self.root = tk.Tk()
        except Exception as error:
            self.skipTest(f"Tkウィンドウを作成できません: {error}")
        self.root.withdraw()
        self.changes = []
        self.pad = VelocityPad(self.root, lambda vx, vy: self.changes.append((vx, vy)))
        self.pad.pack()
        self.root.update_idletasks()

    def tearDown(self):
        if hasattr(self, "root"):
            self.root.destroy()

    def test_left_click_drag_and_release_holds_target(self):
        cx, cy, radius = self.pad._center_x, self.pad._center_y, self.pad._radius
        self.pad._on_left_press(SimpleNamespace(x=cx, y=cy - radius))
        self.pad._on_left_drag(SimpleNamespace(x=cx - radius, y=cy))
        self.pad._on_left_release(SimpleNamespace(x=cx - radius, y=cy))

        self.assertEqual(len(self.changes), 2)
        self.assertAlmostEqual(self.changes[0][0], 1.0, delta=0.03)
        self.assertAlmostEqual(self.changes[-1][1], 1.0, delta=0.03)
        self.assertEqual(self.pad.velocity, self.changes[-1])

    def test_right_click_zeros_and_programmatic_update_is_silent(self):
        self.pad.set_velocity(0.25, -0.5)
        self.assertEqual(self.pad.velocity, (0.25, -0.5))
        self.assertEqual(self.changes, [])

        self.pad._on_right_click(SimpleNamespace(x=1, y=1))
        self.assertEqual(self.pad.velocity, (0.0, 0.0))
        self.assertEqual(self.changes, [(0.0, 0.0)])

    def test_disabled_pad_ignores_mouse_without_writes(self):
        self.pad.set_velocity(0.2, 0.3)
        self.pad._dragging = True
        self.pad.set_enabled(False)
        self.assertFalse(self.pad._dragging)

        event = SimpleNamespace(x=0, y=0)
        self.pad._on_left_press(event)
        self.pad._on_left_drag(event)
        self.pad._on_right_click(event)
        self.assertEqual(self.pad.velocity, (0.2, 0.3))
        self.assertEqual(self.changes, [])

    def test_max_speed_validates_and_clamps_marker_velocity(self):
        self.pad.set_velocity(0.8, 0.6)
        self.pad.set_max_speed(0.5)
        self.assertAlmostEqual(math.hypot(*self.pad.velocity), 0.5)
        self.assertEqual(self.changes, [])
        for value in (0, -0.1, math.inf, math.nan):
            with self.subTest(value=value):
                with self.assertRaises(ValueError):
                    self.pad.set_max_speed(value)


if __name__ == "__main__":
    unittest.main()
