"""マウス位置を移動方向・速度へ変換する、機体シミュレーター用の操作パッド。"""

from __future__ import annotations

import math
import tkinter as tk
from collections.abc import Callable
from typing import Any


def _positive_finite(value: float, name: str) -> float:
    """Return *value* as a float, rejecting unusable geometry or speed limits."""
    try:
        result = float(value)
    except (TypeError, ValueError) as exc:
        raise ValueError(f"{name} must be a finite positive number") from exc
    if not math.isfinite(result) or result <= 0.0:
        raise ValueError(f"{name} must be a finite positive number")
    return result


def pointer_to_velocity(
    x: float,
    y: float,
    centerx: float,
    centery: float,
    radius: float,
    maxspeed: float,
) -> tuple[float, float]:
    """Convert a canvas point to ``(vx, vy)`` inside a circular speed limit.

    The canvas follows the simulator's body coordinates: upward is positive
    forward velocity (``vx``), and leftward is positive lateral velocity
    (``vy``). Points outside the circle retain their direction and are clamped
    to ``max_speed``.
    """
    radius = _positive_finite(radius, "radius")
    maxspeed = _positive_finite(maxspeed, "maxspeed")
    values = (x, y, centerx, centery)
    try:
        x, y, centerx, centery = (float(value) for value in values)
    except (TypeError, ValueError) as exc:
        raise ValueError("pointer coordinates must be finite numbers") from exc
    if not all(math.isfinite(value) for value in (x, y, centerx, centery)):
        raise ValueError("pointer coordinates must be finite numbers")

    forward = centery - y
    left = centerx - x
    distance = math.hypot(forward, left)
    scale = maxspeed / radius
    if distance > radius:
        scale *= radius / distance
    return forward * scale, left * scale


class VelocityPad(tk.Canvas):
    """Compact, resize-aware mouse pad that emits chassis ``(vx, vy)`` targets."""

    def __init__(
        self,
        parent: Any,
        on_change: Callable[[float, float], None],
        max_speed: float = 1.0,
        **kwargs: Any,
    ) -> None:
        if not callable(on_change):
            raise TypeError("on_change must be callable")
        kwargs.setdefault("width", 180)
        kwargs.setdefault("height", 150)
        kwargs.setdefault("background", "white")
        kwargs.setdefault("highlightthickness", 1)
        kwargs.setdefault("highlightbackground", "#a9a9a9")
        kwargs.setdefault("takefocus", True)
        super().__init__(parent, **kwargs)

        self._on_change = on_change
        self._max_speed = _positive_finite(max_speed, "max_speed")
        self._vx = 0.0
        self._vy = 0.0
        self._enabled = True
        self._dragging = False
        self._center_x = 90.0
        self._center_y = 75.0
        self._radius = 50.0

        self.bind("<Configure>", self._on_resize)
        self.bind("<ButtonPress-1>", self._on_left_press)
        self.bind("<B1-Motion>", self._on_left_drag)
        self.bind("<ButtonRelease-1>", self._on_left_release)
        self.bind("<Button-3>", self._on_right_click)
        self._redraw()

    @property
    def max_speed(self) -> float:
        return self._max_speed

    @property
    def velocity(self) -> tuple[float, float]:
        return self._vx, self._vy

    @property
    def enabled(self) -> bool:
        return self._enabled

    def set_enabled(self, enabled: bool) -> None:
        """Enable mouse commands; disabling also cancels an active drag."""
        self._enabled = bool(enabled)
        if not self._enabled:
            self._dragging = False
        self.configure(cursor="crosshair" if self._enabled else "arrow")
        self._redraw()

    def set_velocity(self, vx: float, vy: float) -> None:
        """Move the marker without invoking the command callback."""
        try:
            vx, vy = float(vx), float(vy)
        except (TypeError, ValueError) as exc:
            raise ValueError("velocity components must be finite numbers") from exc
        if not math.isfinite(vx) or not math.isfinite(vy):
            raise ValueError("velocity components must be finite numbers")
        magnitude = math.hypot(vx, vy)
        if magnitude > self._max_speed:
            factor = self._max_speed / magnitude
            vx *= factor
            vy *= factor
        self._vx, self._vy = vx, vy
        self._redraw()

    def set_max_speed(self, value: float) -> None:
        """Set the circular velocity limit and redraw the current target."""
        self._max_speed = _positive_finite(value, "max_speed")
        self.set_velocity(self._vx, self._vy)

    def _on_resize(self, _event: Any = None) -> None:
        self._redraw()

    def _on_left_press(self, event: Any) -> None:
        if not self._enabled:
            return
        self._dragging = True
        self._update_from_pointer(event.x, event.y)

    def _on_left_drag(self, event: Any) -> None:
        if self._enabled and self._dragging:
            self._update_from_pointer(event.x, event.y)

    def _on_left_release(self, _event: Any) -> None:
        # Releasing the button intentionally holds the most recent target.
        self._dragging = False

    def _on_right_click(self, _event: Any) -> None:
        if not self._enabled:
            return
        self._dragging = False
        self._vx = self._vy = 0.0
        self._redraw()
        self._on_change(0.0, 0.0)

    def _update_from_pointer(self, x: float, y: float) -> None:
        self._vx, self._vy = pointer_to_velocity(
            x, y, self._center_x, self._center_y, self._radius, self._max_speed,
        )
        self._redraw()
        self._on_change(self._vx, self._vy)

    def _geometry(self) -> tuple[float, float, float]:
        width = float(self.winfo_width())
        height = float(self.winfo_height())
        if width <= 1.0:
            width = float(self.winfo_reqwidth())
        if height <= 1.0:
            height = float(self.winfo_reqheight())
        width = max(width, 20.0)
        height = max(height, 20.0)
        center_x = width / 2.0
        center_y = height / 2.0
        # Labels occupy a slim band around the circular control area.
        radius = max(4.0, min(width - 58.0, height - 40.0) / 2.0)
        return center_x, center_y, radius

    def _redraw(self) -> None:
        self._center_x, self._center_y, self._radius = self._geometry()
        cx, cy, radius = self._center_x, self._center_y, self._radius
        muted = "#a0a0a0" if not self._enabled else "#607080"
        active = "#9a9a9a" if not self._enabled else "#1976b9"
        fill = "#d9d9d9" if not self._enabled else "#d9effc"

        self.delete("all")
        self.create_oval(cx - radius, cy - radius, cx + radius, cy + radius,
                         outline=muted, width=2, fill="#fafafa")
        self.create_line(cx - radius, cy, cx + radius, cy, fill="#d0d7dc")
        self.create_line(cx, cy - radius, cx, cy + radius, fill="#d0d7dc")
        half = radius * 0.5
        self.create_oval(cx - half, cy - half, cx + half, cy + half,
                         outline="#d7dde1", dash=(2, 3))
        self.create_text(cx, max(8.0, cy - radius - 9.0), text="+vx",
                         fill=muted, font=("TkDefaultFont", 8))
        self.create_text(max(20.0, cx - radius - 15.0), cy, text="左\n+vy",
                         fill=muted, font=("TkDefaultFont", 8), justify="center")

        factor = radius / self._max_speed
        marker_x = cx - self._vy * factor
        marker_y = cy - self._vx * factor
        self.create_line(cx, cy, marker_x, marker_y, fill=active, width=3,
                         arrow=tk.LAST, arrowshape=(7, 9, 3))
        marker_radius = 5.0
        self.create_oval(marker_x - marker_radius, marker_y - marker_radius,
                         marker_x + marker_radius, marker_y + marker_radius,
                         outline=active, fill=fill, width=2)


__all__ = ["VelocityPad", "pointer_to_velocity"]
