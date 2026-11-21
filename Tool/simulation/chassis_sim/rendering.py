"""Persistent Matplotlib renderer for the chassis simulator GUI.

The renderer creates plot artists once and subsequently changes their data and
transforms.  It also uses canvas blitting when the backend supports it, keeping
normal simulation frames out of Matplotlib's comparatively expensive layout
and full-draw paths.
"""

from __future__ import annotations

import math
import sys
from typing import Any, Iterable

from matplotlib.lines import Line2D
from matplotlib.patches import FancyArrowPatch, Rectangle
from matplotlib.transforms import Affine2D

from .recorded_profiles import RECORDED_PROFILE_NAMES, recorded_profile_samples


WHEEL_ORDER = ("FL", "FR", "RL", "RR")
_WHEEL_COLORS = ("tab:blue", "tab:orange", "tab:green", "tab:red")


def _wheel_map(snapshot: dict[str, Any]) -> dict[str, dict[str, Any]]:
    wheels = snapshot.get("wheels", [])
    if isinstance(wheels, dict):
        return wheels
    return {str(wheel.get("name", index)): wheel
            for index, wheel in enumerate(wheels)}


class Renderer:
    """Render a :class:`ChassisSimGUI` using persistent, blitted artists.

    ``draw`` is the normal fast path.  The three ``draw_*`` methods are also
    public for callers that schedule the history plot at a lower frequency.
    Pass ``present=False`` when updating both main axes separately, then call
    ``present_world`` once.
    """

    def __init__(self, gui: Any) -> None:
        self.gui = gui
        self.figure = gui.figure
        self.world_ax = gui.world_ax
        self.robot_ax = gui.robot_ax
        self.history_figure = gui.history_figure
        self.history_ax = gui.history_ax
        self.canvas = gui.canvas
        self.history_canvas = gui.history_canvas
        self.config = gui.config
        self._main_background: Any = None
        self._history_background: Any = None
        self._main_drawing = False
        self._history_drawing = False
        self._main_presenting = False
        self._history_presenting = False
        self._history_selection: str | None = None
        self._history_lines: list[tuple[Line2D, str, str | None]] = []
        self._history_artists: list[Any] = []
        self._world_limits: tuple[float, float, float] | None = None
        self._history_right: float | None = None
        self._history_y_ranges: dict[Any, tuple[float, float]] = {}
        self._recorded_paths: dict[str, tuple[list[float], list[float]]] = {}
        self._recorded_profile_name: str | None = None

        self._disable_layout(self.figure, left=.11, right=.97, bottom=.07,
                             top=.95, hspace=.34)
        self._disable_layout(self.history_figure, left=.15, right=.88,
                             bottom=.13, top=.91)
        self._init_world()
        self._init_robot()
        self._init_history_axes()
        gui._history_twin = None

        self._main_draw_cid = self.canvas.mpl_connect(
            "draw_event", self._capture_main_background)
        self._history_draw_cid = self.history_canvas.mpl_connect(
            "draw_event", self._capture_history_background)
        self._main_resize_cid = self.canvas.mpl_connect(
            "resize_event", lambda _event: self._invalidate_main())
        self._history_resize_cid = self.history_canvas.mpl_connect(
            "resize_event", lambda _event: self._invalidate_history())

        # One full draw per figure establishes ticks, labels, and clean blit
        # backgrounds.  Animated artists are deliberately excluded from it.
        self._full_main_draw()
        self._full_history_draw()

    @staticmethod
    def _disable_layout(figure: Any, **adjust: float) -> None:
        try:
            figure.set_layout_engine(None)
        except (AttributeError, TypeError):
            try:
                figure.set_constrained_layout(False)
            except AttributeError:
                pass
        figure.subplots_adjust(**adjust)

    @staticmethod
    def _arrow(ax: Any, color: str, linewidth: float = 1.5,
               linestyle: str = "-", label: str | None = None) -> FancyArrowPatch:
        artist = FancyArrowPatch(
            (0.0, 0.0), (0.0, 0.0), arrowstyle="-|>", mutation_scale=8,
            color=color, linewidth=linewidth, linestyle=linestyle,
            label=label or "", shrinkA=0.0, shrinkB=0.0, animated=True,
        )
        ax.add_patch(artist)
        return artist

    def _init_world(self) -> None:
        ax = self.world_ax
        ax.clear()
        ax.set_title("世界座標の軌跡 (x前 / y左)")
        ax.set_xlabel("x [m]")
        ax.set_ylabel("y [m]")
        ax.grid(True, alpha=.25)
        ax.set_aspect("equal", adjustable="box")
        self.world_trajectory, = ax.plot([], [], color="tab:blue",
                                         linewidth=1.2, label="シミュレーター", animated=True)
        self.world_recorded_trajectory, = ax.plot(
            [], [], color="tab:red", linestyle="--", linewidth=1.2,
            label="実試合ログ", animated=True,
        )
        self.world_body = Rectangle((0.0, 0.0), 1.0, 1.0, fill=False,
                                    color="black", linewidth=1.5,
                                    animated=True)
        ax.add_patch(self.world_body)
        self.world_heading = self._arrow(ax, "black", 1.5)
        self.world_actual_velocity = self._arrow(
            ax, "tab:green", 1.5, label="実速度")
        self.world_target_velocity = self._arrow(
            ax, "tab:orange", 1.2, "--", "目標速度")
        self.world_cg = ax.text(0.0, 0.0, " CG", fontsize=7, va="bottom",
                                animated=True)
        ax.legend(handles=[self.world_trajectory, self.world_recorded_trajectory,
                           self.world_actual_velocity,
                           self.world_target_velocity],
                  loc="upper left", fontsize=7)
        self._world_artists = [
            self.world_trajectory, self.world_recorded_trajectory,
            self.world_body, self.world_heading,
            self.world_actual_velocity, self.world_target_velocity,
            self.world_cg,
        ]

    def _init_robot(self) -> None:
        ax = self.robot_ax
        ax.clear()
        ax.set_title("機体拡大: 赤=トルク/r / 紫=横摩擦 [N]")
        ax.set_xlabel("車体 x [m]")
        ax.set_ylabel("車体 y [m]")
        ax.grid(True, alpha=.2)
        ax.set_aspect("equal", adjustable="box")
        self.robot_body = Rectangle((0.0, 0.0), 1.0, 1.0, fill=False,
                                    color="black", animated=True)
        ax.add_patch(self.robot_body)
        self.robot_cg_marker, = ax.plot([0.0], [0.0], marker="+",
                                        color="black", animated=True)
        self.robot_cg = ax.text(0.0, 0.0, " CG", fontsize=7, va="bottom",
                                animated=True)
        self.robot_velocity = self._arrow(ax, "tab:green", 1.5)
        self.robot_acceleration = self._arrow(ax, "tab:orange", 2.2, label="実加速度")
        self.robot_drive_acceleration = self._arrow(ax, "tab:red", 1.5, "--", "駆動（接地縦力）/m")
        self.robot_lateral_acceleration = self._arrow(ax, "tab:purple", 1.5, "--", "横摩擦/m")
        ax.legend(handles=[self.robot_acceleration, self.robot_drive_acceleration,
                           self.robot_lateral_acceleration], loc="upper left", fontsize=7)
        self.robot_acceleration_scale = ax.text(.98, .02, "", transform=ax.transAxes,
                                                ha="right", fontsize=7, animated=True)
        self.robot_wheels: dict[str, tuple[Line2D, Line2D,
                                           FancyArrowPatch, FancyArrowPatch, Any]] = {}
        artists: list[Any] = [self.robot_body, self.robot_cg_marker,
                              self.robot_cg, self.robot_velocity, self.robot_acceleration,
                              self.robot_drive_acceleration, self.robot_lateral_acceleration,
                              self.robot_acceleration_scale]
        self.robot_force_reference = self._arrow(ax, "black", 1.1)
        self.robot_force_reference_label = ax.text(0, 0, "1 N", fontsize=8, animated=True)
        artists.extend((self.robot_force_reference, self.robot_force_reference_label))
        for name in WHEEL_ORDER:
            actual, = ax.plot([], [], color="tab:blue", linewidth=3,
                              animated=True)
            target, = ax.plot([], [], color="tab:orange", linestyle="--",
                              linewidth=2, animated=True)
            force = self._arrow(ax, "tab:red", 1.3)
            lateral_force = self._arrow(ax, "tab:purple", 1.3)
            label = ax.text(0.0, 0.0, name, fontsize=8, ha="center",
                            animated=True)
            self.robot_wheels[name] = actual, target, force, lateral_force, label
            artists.extend((actual, target, force, lateral_force, label))
        self._robot_artists = artists

    def _init_history_axes(self) -> None:
        ax = self.history_ax
        ax.clear()
        ax.set_xlabel("時間 [s]")
        ax.grid(True, alpha=.25)
        ax.set_xlim(-10.0, 0.0)

    def _history_options(self) -> dict[str, tuple[str, ...]]:
        module = sys.modules.get(self.gui.__class__.__module__)
        options = getattr(module, "HISTORY_OPTIONS", None)
        return options if isinstance(options, dict) else {}

    def _configure_history(self, selection: str) -> None:
        previous = getattr(self.gui, "_history_twin", None)
        if previous is not None:
            previous.remove()
        self.gui._history_twin = None
        previous_accel = getattr(self, "_acceleration_ax", None)
        if previous_accel is not None:
            previous_accel.remove()
        self._acceleration_ax = None
        self.history_figure.subplots_adjust(right=.74 if selection == "車体速度" else .88)
        self._init_history_axes()
        ax = self.history_ax
        ax.set_title(selection)
        fields = self._history_options().get(selection,
                                              ("body_vx", "body_vy", "omega"))
        lines: list[tuple[Line2D, str, str | None]] = []
        artists: list[Any] = []
        if tuple(fields) == ("body_vx", "body_vy", "omega"):
            for actual, target, command, color in (
                    ("body_vx", "target_vx", "command_vx", "tab:blue"),
                    ("body_vy", "target_vy", "command_vy", "tab:orange")):
                for field, style in ((actual, "-"), (target, "--"),
                                     (command, ":")):
                    line, = ax.plot([], [], color=color, linestyle=style,
                                    label=field, animated=True)
                    lines.append((line, field, None))
                    artists.append(line)
            ax.set_ylabel("並進速度 [m/s]")
            yaw_ax = ax.twinx()
            self.gui._history_twin = yaw_ax
            yaw_ax.set_ylabel("ω [rad/s]", rotation=0)
            yaw_ax.yaxis.set_label_coords(1.09, 1.025)
            for field, style in (("omega", "-"), ("target_omega", "--"),
                                 ("command_omega", ":")):
                line, = yaw_ax.plot([], [], color="tab:purple",
                                    linestyle=style, label=field, animated=True)
                lines.append((line, field, None))
                artists.append(line)
            accel_ax = ax.twinx()
            self._acceleration_ax = accel_ax
            accel_ax.spines["right"].set_position(("outward", 42))
            accel_ax.set_ylabel("加速度 [m/s²]")
            for field, color, label in (("accel_tangent", "tab:green", "進行方向加速度"),
                                        ("accel_normal", "tab:red", "横方向加速度")):
                line, = accel_ax.plot([], [], color=color, label=label, animated=True)
                lines.append((line, field, None))
                artists.append(line)
            handles = [item[0] for item in lines]
            ax.legend(handles, [item.get_label() for item in handles],
                      loc="upper left", fontsize=7, ncol=2)
        elif selection == "車輪オドメトリ":
            yaw_ax = ax.twinx()
            self.gui._history_twin = yaw_ax
            yaw_ax.set_ylabel("ω [rad/s]")
            ax.set_ylabel("並進速度 [m/s]")
            for field, target_axis, color in zip(fields, (ax, ax, yaw_ax), ("tab:blue", "tab:orange", "tab:purple")):
                line, = target_axis.plot([], [], color=color, label=field, animated=True)
                lines.append((line, field, None))
                artists.append(line)
            ax.legend(artists, fields, loc="upper left", fontsize=7)
        elif tuple(fields) == ("yaw", "target_yaw"):
            for field, style in (("yaw", "-"), ("target_yaw", "--")):
                line, = ax.plot([], [], linestyle=style, label=field, animated=True)
                lines.append((line, field, None))
                artists.append(line)
            ax.set_ylabel("機体姿勢 [deg]")
            ax.legend(loc="upper left", fontsize=7)
        else:
            for name, color in zip(WHEEL_ORDER, _WHEEL_COLORS):
                for field in fields:
                    line, = ax.plot([], [], color=color,
                                    linestyle=({"drive_force": "-", "force_long": ":", "force_lat": "--", "ff_current": "--"}.get(field, "--" if field.startswith("target") else "-")),
                                    label=f"{name} {field}", linewidth=1,
                                    animated=True)
                    lines.append((line, field, name))
                    artists.append(line)
            unit = {("angle", "target_angle"): "角度 [deg]",
                    ("speed", "target_speed"): "周速度 [m/s]",
                    ("current", "ff_current"): "電流 [A]",
                    ("drive_force", "force_long", "force_lat"): "力 [N]（実線:トルク/r 点線:接地縦力 破線:横力）"}.get(tuple(fields), "")
            ax.set_ylabel(unit)
            ax.legend(loc="upper left", fontsize=7, ncol=2)
        self._history_lines = lines
        self._history_artists = artists
        self._history_selection = selection
        self._history_right = None
        self._history_y_ranges.clear()
        self._full_history_draw()

    def _invalidate_main(self) -> None:
        self._main_background = None

    def _invalidate_history(self) -> None:
        self._history_background = None

    def _capture_main_background(self, _event: Any = None) -> None:
        self._main_background = self.canvas.copy_from_bbox(self.figure.bbox)
        # Toolbar actions and resize draws happen outside Renderer.  Animated
        # artists are omitted from those full draws, so overlay them before the
        # event loop presents the new buffer.
        if not self._main_drawing and not self._main_presenting:
            self._main_presenting = True
            try:
                for artist in (*self._world_artists, *self._robot_artists):
                    if artist.get_visible():
                        artist.axes.draw_artist(artist)
                self.canvas.blit(self.figure.bbox)
            finally:
                self._main_presenting = False

    def _capture_history_background(self, _event: Any = None) -> None:
        self._history_background = self.history_canvas.copy_from_bbox(
            self.history_figure.bbox)
        if not self._history_drawing and not self._history_presenting:
            self._history_presenting = True
            try:
                for artist in self._history_artists:
                    if artist.get_visible():
                        artist.axes.draw_artist(artist)
                self.history_canvas.blit(self.history_figure.bbox)
            finally:
                self._history_presenting = False

    def _full_main_draw(self) -> None:
        self._main_drawing = True
        try:
            self.canvas.draw()
            self._main_background = self.canvas.copy_from_bbox(self.figure.bbox)
        finally:
            self._main_drawing = False

    def _full_history_draw(self) -> None:
        self._history_drawing = True
        try:
            self.history_canvas.draw()
            self._history_background = self.history_canvas.copy_from_bbox(
                self.history_figure.bbox)
        finally:
            self._history_drawing = False

    @staticmethod
    def _set_arrow(artist: FancyArrowPatch, start: tuple[float, float],
                   delta: tuple[float, float]) -> None:
        artist.set_positions(start, (start[0] + delta[0], start[1] + delta[1]))

    def draw_world(self, snapshot: dict[str, Any], trajectory_x: Iterable[float],
                   trajectory_y: Iterable[float], present: bool = False) -> None:
        self.config = self.gui.config
        xs, ys = list(trajectory_x), list(trajectory_y)
        self.world_trajectory.set_data(xs, ys)
        scenario = str(self.gui.scenario_var.get())
        recorded_x: list[float] = []
        recorded_y: list[float] = []
        if scenario in RECORDED_PROFILE_NAMES:
            if scenario not in self._recorded_paths:
                samples = recorded_profile_samples(scenario)
                self._recorded_paths[scenario] = (
                    [row["logged_pose_x"] for row in samples],
                    [row["logged_pose_y"] for row in samples],
                )
            recorded_x, recorded_y = self._recorded_paths[scenario]
            self.world_recorded_trajectory.set_data(recorded_x, recorded_y)
            self.world_recorded_trajectory.set_visible(True)
        else:
            self.world_recorded_trajectory.set_data([], [])
            self.world_recorded_trajectory.set_visible(False)
        x, y, yaw = (float(snapshot.get(key, 0.0))
                     for key in ("x", "y", "yaw"))
        radius = max(float(self.config.contact_radius), .02)
        cg_x, cg_y = float(self.config.cg_x), float(self.config.cg_y)
        self.world_body.set_bounds(-radius - cg_x, -radius - cg_y,
                                   2 * radius, 2 * radius)
        self.world_body.set_transform(Affine2D().rotate(yaw).translate(x, y)
                                      + self.world_ax.transData)
        self._set_arrow(self.world_heading, (x, y),
                        (radius * math.cos(yaw), radius * math.sin(yaw)))
        self.world_cg.set_position((x, y))
        actual = (float(snapshot.get("vx", 0.0)),
                  float(snapshot.get("vy", 0.0)))
        tx = float(snapshot.get("target_vx", 0.0))
        ty = float(snapshot.get("target_vy", 0.0))
        target = (math.cos(yaw) * tx - math.sin(yaw) * ty,
                  math.sin(yaw) * tx + math.cos(yaw) * ty)
        scale = radius * .8
        self._set_arrow(self.world_actual_velocity, (x, y),
                        (actual[0] * scale, actual[1] * scale))
        self._set_arrow(self.world_target_velocity, (x, y),
                        (target[0] * scale, target[1] * scale))

        extent = 1.5  # 通常は常に3 m角を表示する。
        center_x, center_y = x, y
        if recorded_x and recorded_y:
            view_x = [*recorded_x, *xs, x]
            view_y = [*recorded_y, *ys, y]
            center_x = (min(view_x) + max(view_x)) * 0.5
            center_y = (min(view_y) + max(view_y)) * 0.5
            extent = max(extent, (max(view_x) - min(view_x)) * 0.55,
                         (max(view_y) - min(view_y)) * 0.55)
        old = self._world_limits
        profile_changed = scenario != self._recorded_profile_name
        self._recorded_profile_name = scenario
        needs_view = old is None or profile_changed or extent > old[2] * 1.08
        if old is not None and not needs_view:
            margin = old[2] * .72
            needs_view = abs(center_x - old[0]) > margin or abs(center_y - old[1]) > margin
        if needs_view:
            self.world_ax.set_xlim(center_x - extent, center_x + extent)
            self.world_ax.set_ylim(center_y - extent, center_y + extent)
            self._world_limits = (center_x, center_y, extent)
            self._full_main_draw()
        if present:
            self.present_world()

    def draw_robot(self, snapshot: dict[str, Any], present: bool = False) -> None:
        self.config = self.gui.config
        radius = max(float(self.config.contact_radius), .02)
        cg_x, cg_y = float(self.config.cg_x), float(self.config.cg_y)
        self.robot_body.set_bounds(-radius - cg_x, -radius - cg_y,
                                   2 * radius, 2 * radius)
        wheels = _wheel_map(snapshot)
        # Fixed conversion for a given geometry; never normalize by instantaneous force.
        force_scale = radius * .15
        self._set_arrow(self.robot_force_reference, (-radius, -radius * 1.5),
                        (force_scale, 0.0))
        self.robot_force_reference_label.set_position((-radius + force_scale, -radius * 1.5))
        drive_x = drive_y = lateral_x = lateral_y = 0.0
        length = radius * .5
        for name in WHEEL_ORDER:
            actual_line, target_line, force_arrow, lateral_arrow, label = self.robot_wheels[name]
            wheel = wheels.get(name)
            for artist in (actual_line, target_line, force_arrow, lateral_arrow, label):
                artist.set_visible(wheel is not None)
            if wheel is None:
                continue
            wx = float(wheel.get("x", 0.0)) - cg_x
            wy = float(wheel.get("y", 0.0)) - cg_y
            angle = float(wheel.get("angle", 0.0))
            target = float(wheel.get("target_angle", angle))
            actual_line.set_data(
                [wx - length * math.cos(angle), wx + length * math.cos(angle)],
                [wy - length * math.sin(angle), wy + length * math.sin(angle)])
            target_line.set_data(
                [wx - length * math.cos(target), wx + length * math.cos(target)],
                [wy - length * math.sin(target), wy + length * math.sin(target)])
            drive = float(wheel.get("drive_force",
                                     float(wheel.get("torque", 0.0)) / self.config.wheel_radius))
            lateral = float(wheel.get("force_lat", 0.0))
            longitudinal = float(wheel.get("force_long", 0.0))
            drive_x += longitudinal * math.cos(angle)
            drive_y += longitudinal * math.sin(angle)
            lateral_x -= lateral * math.sin(angle)
            lateral_y += lateral * math.cos(angle)
            # Wheel forward=(cos, sin), wheel left=(-sin, cos), both in body frame.
            self._set_arrow(force_arrow, (wx, wy),
                            (drive * math.cos(angle) * force_scale,
                             drive * math.sin(angle) * force_scale))
            self._set_arrow(lateral_arrow, (wx, wy),
                            (-lateral * math.sin(angle) * force_scale,
                             lateral * math.cos(angle) * force_scale))
            force_arrow.set_visible(abs(drive) > 1e-9)
            lateral_arrow.set_visible(abs(lateral) > 1e-9)
            label.set_position((wx, wy + radius * .18))
        # Physical acceleration in body axes, not derivative of rotating body velocity.
        yaw = float(snapshot.get("yaw", 0.0))
        ax = float(snapshot.get("ax", 0.0))
        ay = float(snapshot.get("ay", 0.0))
        accel_scale = radius * .15
        self.robot_acceleration_scale.set_text("中心の加速度: 1 m/s² = %.3f m" % accel_scale)
        for arrow, vx, vy in (
            (self.robot_acceleration, ax * math.cos(yaw) + ay * math.sin(yaw),
             -ax * math.sin(yaw) + ay * math.cos(yaw)),
            (self.robot_drive_acceleration, drive_x / self.config.mass, drive_y / self.config.mass),
            (self.robot_lateral_acceleration, lateral_x / self.config.mass, lateral_y / self.config.mass),
        ):
            self._set_arrow(arrow, (0.0, 0.0), (vx * accel_scale, vy * accel_scale))
            arrow.set_visible(math.hypot(vx, vy) > 1e-9)
        self._set_arrow(self.robot_velocity, (0.0, 0.0),
                        (float(snapshot.get("body_vx", 0.0)) * radius * .4,
                         float(snapshot.get("body_vy", 0.0)) * radius * .4))
        limits = (-radius * 1.8, radius * 1.8)
        if tuple(self.robot_ax.get_xlim()) != limits:
            self.robot_ax.set_xlim(*limits)
            self.robot_ax.set_ylim(*limits)
            self._full_main_draw()
        if present:
            self.present_world()

    def present_world(self) -> None:
        if self._main_background is None:
            self._full_main_draw()
        try:
            self._main_presenting = True
            try:
                self.canvas.restore_region(self._main_background)
                for artist in (*self._world_artists, *self._robot_artists):
                    if artist.get_visible():
                        artist.axes.draw_artist(artist)
                self.canvas.blit(self.figure.bbox)
            finally:
                self._main_presenting = False
        except (AttributeError, RuntimeError):
            self.canvas.draw_idle()

    # Name used by the GUI scheduler: both main axes share one canvas.
    present_scene = present_world

    def draw_history(self, history: Iterable[dict[str, Any]],
                     selection: str, present: bool = False) -> None:
        if selection != self._history_selection:
            self._configure_history(selection)
        rows = list(history)
        times = [float(item.get("time", 0.0)) for item in rows]
        for line, field, wheel_name in self._history_lines:
            if field in ("accel_tangent", "accel_normal"):
                values = []
                for row in rows:
                    vx, vy = float(row.get("vx", 0.0)), float(row.get("vy", 0.0))
                    speed = math.hypot(vx, vy)
                    if speed < 1e-3:
                        values.append(math.nan)  # Direction is undefined near rest.
                        continue
                    ax, ay = float(row.get("ax", 0.0)), float(row.get("ay", 0.0))
                    values.append((ax * vx + ay * vy) / speed if field == "accel_tangent"
                                  else (-ax * vy + ay * vx) / speed)
            elif wheel_name is None:
                values = [float(item.get(field, 0.0)) for item in rows]
                if field in ("yaw", "target_yaw"):
                    values = [math.degrees(v) for v in values]
                    if field == "target_yaw":
                        values = [v if row.get("yaw_control", 0.0) else math.nan for v, row in zip(values, rows)]
            else:
                values = [float(_wheel_map(item).get(wheel_name, {}).get(field, 0.0))
                          for item in rows]
                if field in ("angle", "target_angle"):
                    values = [math.degrees(value) for value in values]
            line.set_data(times, values)
        if times:
            right = math.ceil(times[-1] * 2.0) / 2.0
            limits_changed = self._autoscale_history()
            if self._history_right != right:
                self.history_ax.set_xlim(right - 10.0, right)
                self._history_right = right
                self._full_history_draw()
            elif limits_changed:
                self._full_history_draw()
        if present:
            self.present_history()

    def _autoscale_history(self) -> bool:
        changed = False
        axes = [self.history_ax]
        twin = getattr(self.gui, "_history_twin", None)
        if twin is not None:
            axes.append(twin)
        if getattr(self, "_acceleration_ax", None) is not None:
            axes.append(self._acceleration_ax)
        for ax in axes:
            ax.relim(visible_only=True)
            data_low, data_high = ax.dataLim.intervaly
            if not math.isfinite(data_low) or not math.isfinite(data_high):
                continue
            if data_low == data_high:
                padding = max(abs(data_low) * .1, .05)
            else:
                padding = (data_high - data_low) * .08
            wanted = (data_low - padding, data_high + padding)
            current = self._history_y_ranges.get(ax)
            if (current is None or wanted[0] < current[0]
                    or wanted[1] > current[1]):
                if current is not None:
                    wanted = (min(wanted[0], current[0]), max(wanted[1], current[1]))
                ax.set_ylim(*wanted)
                self._history_y_ranges[ax] = wanted
                changed = True
        return changed

    def present_history(self) -> None:
        if self._history_background is None:
            self._full_history_draw()
        try:
            self._history_presenting = True
            try:
                self.history_canvas.restore_region(self._history_background)
                for artist in self._history_artists:
                    if artist.get_visible():
                        artist.axes.draw_artist(artist)
                self.history_canvas.blit(self.history_figure.bbox)
            finally:
                self._history_presenting = False
        except (AttributeError, RuntimeError):
            self.history_canvas.draw_idle()

    def draw(self, snapshot: dict[str, Any], history: Iterable[dict[str, Any]],
             trajectory_x: Iterable[float], trajectory_y: Iterable[float],
             selection: str) -> None:
        self.draw_world(snapshot, trajectory_x, trajectory_y, present=False)
        self.draw_robot(snapshot, present=False)
        self.present_world()
        self.draw_history(history, selection, present=True)

    def reset(self) -> None:
        """Invalidate cached backgrounds after configuration or theme changes."""
        self.config = self.gui.config
        self._world_limits = None
        self._history_right = None
        self._history_y_ranges.clear()
        self._main_background = None
        self._history_background = None
        self._full_main_draw()
        self._full_history_draw()

    def close(self) -> None:
        """Disconnect callbacks and release references held by Matplotlib."""
        for canvas, connection in (
                (self.canvas, self._main_draw_cid),
                (self.canvas, self._main_resize_cid),
                (self.history_canvas, self._history_draw_cid),
                (self.history_canvas, self._history_resize_cid)):
            canvas.mpl_disconnect(connection)
        self._main_background = None
        self._history_background = None
