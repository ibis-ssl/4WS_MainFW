"""4輪独立操舵シャーシの設定、制御、接触力学、および決定論的時間積分を担う。"""

from __future__ import annotations

from dataclasses import asdict, dataclass, fields
import math
from typing import Any, Iterable, Mapping, Sequence

import numpy as np


_G = 9.81
_TWO_PI = 2.0 * math.pi
_WHEEL_NAMES = ("FL", "FR", "RL", "RR")
# 既存の表示順は維持し、車体中心基準の座標とMain側の車輪番号を対応させる。
_MAIN_WHEEL_POSITIONS = ((0.042, 0.052), (0.042, -0.052), (-0.050, 0.044), (-0.050, -0.044))


@dataclass
class Config:
    mass: float = 2.0
    cg_x: float = 0.0
    cg_y: float = 0.0
    cg_height: float = 0.04
    yaw_inertia: float = 0.0081
    contact_radius: float = 0.067
    wheel_positions: tuple[tuple[float, float], ...] | None = _MAIN_WHEEL_POSITIONS
    wheel_radius: float = 0.009
    drive_ratio: float = 3.3
    mu: float = 0.8
    voltage: float = 22.2
    motor_kt: float = 0.005
    drive_efficiency: float = 1.0
    current_limit: float = 5.0
    motor_no_load_rpm_24v: float = 18000.0
    wheel_inertia: float = 3.0e-6
    steering_counts_per_turn: float = 387286.0
    steering_motor_rpm: float = 30000.0
    steering_limit_deg: float = 370.0
    steering_tau: float = 0.04
    angle_hysteresis_deg: float = 5.0
    velocity_response: float = 0.01
    yaw_acceleration_limit: float = 8.0 * 2.0 * math.pi
    yaw_dead_zone_deg: float = 1.0
    yaw_low_accel_zone_deg: float = 10.0
    wheel_kp: float = 40.0
    wheel_ki: float = 5.0
    drive_controller: str = "scut"
    contact_model: str = "friction"
    acceleration_limit: float = 1.0
    acceleration_ff: float = 0.0
    dt: float = 0.001
    control_period: float = 0.002
    drive_period: float = 0.002
    contact_iterations: int = 12

    def validate(self) -> None:
        """設定値を検証し、不正なら ``ValueError`` を送出する。"""
        numeric = {f.name: getattr(self, f.name) for f in fields(self)
                   if f.name not in {"wheel_positions", "drive_controller", "contact_model"}}
        for name, value in numeric.items():
            if isinstance(value, bool) or not isinstance(value, (int, float)):
                raise ValueError(f"{name} は数値である必要があります")
            if not math.isfinite(float(value)):
                raise ValueError(f"{name} は有限値である必要があります")

        positive = (
            "mass", "yaw_inertia", "contact_radius", "wheel_radius",
            "drive_ratio", "voltage", "motor_kt", "drive_efficiency",
            "current_limit", "motor_no_load_rpm_24v", "wheel_inertia",
            "steering_counts_per_turn", "steering_motor_rpm",
            "steering_limit_deg", "steering_tau", "velocity_response",
            "yaw_acceleration_limit",
            "dt", "control_period", "drive_period", "acceleration_limit",
        )
        for name in positive:
            if float(numeric[name]) <= 0.0:
                raise ValueError(f"{name} は正である必要があります")
        if self.cg_height < 0.0 or self.mu < 0.0:
            raise ValueError("cg_height と mu は0以上である必要があります")
        if self.angle_hysteresis_deg < 0.0:
            raise ValueError("angle_hysteresis_deg は0以上である必要があります")
        if self.yaw_dead_zone_deg < 0.0 or self.yaw_low_accel_zone_deg < self.yaw_dead_zone_deg:
            raise ValueError("yawの不感帯と低加速範囲が不正です")
        if self.wheel_kp < 0.0 or self.wheel_ki < 0.0:
            raise ValueError("wheel_kp と wheel_ki は0以上である必要があります")
        if self.drive_efficiency > 1.0:
            raise ValueError("drive_efficiency は1以下である必要があります")
        positions = self.contact_positions()
        # 配置順はFL→RL→RR→FRで外周を一周する。各辺の内側に重心があることを確認する。
        polygon = [positions[i] for i in (0, 2, 3, 1)]
        for (x, y), (nx, ny) in zip(polygon, polygon[1:] + polygon[:1]):
            if (nx - x) * (self.cg_y - y) - (ny - y) * (self.cg_x - x) <= 0.0:
                raise ValueError("重心は接地点の支持多角形の内側にある必要があります")
        if self.drive_controller not in ("scut", "pi_ff", "legacy_pi"):
            raise ValueError("drive_controller は scut、pi_ff、legacy_pi のいずれかです")
        if self.contact_model not in ("no_slip", "friction"):
            raise ValueError("contact_model は no_slip または friction です")
        if self.acceleration_ff < 0.0:
            raise ValueError("acceleration_ff は0以上である必要があります")
        if isinstance(self.contact_iterations, bool) or not isinstance(self.contact_iterations, int):
            raise ValueError("contact_iterations は整数である必要があります")
        if self.contact_iterations < 1:
            raise ValueError("contact_iterations は1以上である必要があります")
        for name in ("control_period", "drive_period"):
            steps = getattr(self, name) / self.dt
            nearest_steps = round(steps)
            if nearest_steps < 1 or not math.isclose(steps, nearest_steps, rel_tol=0.0, abs_tol=1.0e-9):
                raise ValueError(f"{name} は dt の1以上の整数倍である必要があります")

    def contact_positions(self) -> tuple[tuple[float, float], ...]:
        if self.wheel_positions is None:
            a = self.contact_radius / math.sqrt(2.0)
            return ((a, a), (a, -a), (-a, a), (-a, -a))
        try:
            positions = tuple(tuple(point) for point in self.wheel_positions)
            if len(positions) == 4 and all(len(point) == 2 and all(
                    isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v) for v in point)
                    for point in positions):
                fl, fr, rl, rr = positions
                if fl[0] > 0 and fl[1] > 0 and fr[0] > 0 > fr[1] and rl[0] < 0 < rl[1] and rr[0] < 0 and rr[1] < 0:
                    return positions
        except TypeError:
            pass
        raise ValueError("wheel_positions はFL・FR・RL・RRの順に車体中心基準の(x, y)を4点指定してください")

    @classmethod
    def steer_reference(cls, dt: float = 0.001, **changes: Any) -> "Config":
        """移植前の速度評価を再現するための設定を返す。"""
        defaults = dict(wheel_positions=None, current_limit=10.0, drive_controller="legacy_pi",
                        contact_model="friction", control_period=0.01, drive_period=dt)
        return cls(dt=dt, **(defaults | changes))

    def to_dict(self) -> dict[str, Any]:
        self.validate()
        result = asdict(self)
        if self.wheel_positions is not None:
            result["wheel_positions"] = [list(point) for point in self.contact_positions()]
        return result

    @classmethod
    def from_dict(cls, data: Mapping[str, Any]) -> "Config":
        if not isinstance(data, Mapping):
            raise ValueError("設定は辞書である必要があります")
        known = {f.name for f in fields(cls)}
        unknown = set(data) - known
        if unknown:
            raise ValueError(f"未知の設定項目: {', '.join(sorted(map(str, unknown)))}")
        try:
            result = cls(**dict(data))
        except TypeError as exc:
            raise ValueError(str(exc)) from exc
        result.validate()
        return result


@dataclass(frozen=True)
class Command:
    vx: float = 0.0
    vy: float = 0.0
    omega: float = 0.0
    frame: str = "body"
    target_yaw: float | None = None
    acceleration_limit: float | None = None  # Legacy metadata, not a motion limit.
    angular_velocity_limit: float | None = None

    def __post_init__(self) -> None:
        for name in ("vx", "vy", "omega"):
            value = getattr(self, name)
            if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(float(value)):
                raise ValueError(f"{name} は有限の数値である必要があります")
        if self.frame not in ("body", "world"):
            raise ValueError("frame は body または world である必要があります")
        for name in ("target_yaw", "acceleration_limit", "angular_velocity_limit"):
            value = getattr(self, name)
            if value is not None and (isinstance(value, bool) or not isinstance(value, (int, float))
                                      or not math.isfinite(float(value))):
                raise ValueError(f"{name} はNoneまたは有限の数値である必要があります")
        if self.acceleration_limit is not None and self.acceleration_limit <= 0.0:
            raise ValueError("acceleration_limit は正である必要があります")
        if self.angular_velocity_limit is not None and self.angular_velocity_limit < 0.0:
            raise ValueError("angular_velocity_limit は0以上である必要があります")


def inverse_kinematics(
    vx: float,
    vy: float,
    omega: float,
    positions: Iterable[Sequence[float]],
) -> list[tuple[float, float]]:
    """車体系速度から各接地点の操舵角と符号付き周速度を求める。"""
    result: list[tuple[float, float]] = []
    for position in positions:
        if len(position) != 2:
            raise ValueError("輪位置は(x, y)で指定してください")
        x, y = float(position[0]), float(position[1])
        wheel_vx = float(vx) - float(omega) * y
        wheel_vy = float(vy) + float(omega) * x
        speed = math.hypot(wheel_vx, wheel_vy)
        angle = math.atan2(wheel_vy, wheel_vx) if speed > 1.0e-12 else 0.0
        result.append((angle, speed))
    return result


def select_angle(
    angle: float,
    speed: float,
    current: float,
    previous: float,
    limit: float,
    hysteresis: float,
) -> tuple[float, float]:
    """許容範囲内の等価な操舵角を、前回選択へのヒステリシス付きで選ぶ。"""
    values = (angle, speed, current, previous, limit, hysteresis)
    if not all(math.isfinite(float(value)) for value in values) or limit <= 0.0 or hysteresis < 0.0:
        raise ValueError("操舵角選択の引数が不正です")
    if abs(speed) <= 1.0e-12:
        return min(limit, max(-limit, previous)), 0.0

    candidates: list[tuple[float, float]] = []
    for base, signed_speed in ((angle, speed), (angle + math.pi, -speed)):
        k_min = math.ceil((-limit - base) / _TWO_PI - 1.0e-12)
        k_max = math.floor((limit - base) / _TWO_PI + 1.0e-12)
        for k in range(k_min, k_max + 1):
            candidates.append((base + _TWO_PI * k, signed_speed))
    if not candidates:
        raise ValueError("操舵角の許容範囲に等価角がありません")

    best = min(candidates, key=lambda item: (abs(item[0] - current), abs(item[0] - previous), item[0]))
    retained = min(candidates, key=lambda item: (abs(item[0] - previous), abs(item[0] - current), item[0]))
    if abs(retained[0] - current) <= abs(best[0] - current) + hysteresis:
        return retained
    return best


class Simulator:
    """固定刻みで上位制御、車輪アクチュエータ、接触インパルスを計算する。"""

    def __init__(self, config: Config | None = None):
        self.config = config if config is not None else Config()
        self.config.validate()
        self.positions = self.config.contact_positions()
        # 並進状態は重心の速度・位置とする。輪の公開位置は車体中心基準のまま、
        # 運動学とモーメント計算には重心から接地点までの腕を使う。
        self._lever_positions = tuple(
            (x - self.config.cg_x, y - self.config.cg_y) for x, y in self.positions
        )
        self._wheel_to_body = np.linalg.pinv(np.asarray([
            row for x, y in self.positions for row in ((1.0, 0.0, -y), (0.0, 1.0, x))
        ]))
        self.reset()

    def reset(self) -> dict[str, Any]:
        self.time = 0.0
        self._next_drive_time = 0.0
        self.x = self.y = self.yaw = 0.0
        self.odom_x = self.odom_y = self.odom_yaw = 0.0
        self.vx = self.vy = self.omega = 0.0
        self.ax = self.ay = self.alpha = 0.0
        self.command = Command()
        self.target_vx = self.target_vy = self.target_omega = 0.0
        self.command_omega_reference = 0.0
        self.accel_scale = 1.0
        self.status = "running"
        self.limits: list[str] = []
        self._next_control_time = 0.0
        initial_loads = self._normal_loads()
        if initial_loads is None:
            # Config.validate()でも静止支持範囲を検査するが、数値誤差に備える。
            raise ValueError("静止時の輪荷重を計算できません")
        self._normal_forces = initial_loads
        self._wheels = [
            {
                "angle": 0.0, "target_angle": 0.0, "omega": 0.0,
                "target_speed": 0.0, "integral": 0.0, "motor_rpm": 0.0,
                "current": 0.0, "ff_current": 0.0, "torque": 0.0, "normal_force": float(self._normal_forces[i]),
                "previous_rpm": None, "derivative": 0.0, "previous_speed_target": 0.0,
                "force_long": 0.0, "force_lat": 0.0, "slip_long": 0.0,
                "slip_lat": 0.0, "friction_usage": 0.0, "limits": [],
            }
            for i in range(4)
        ]
        return self.snapshot()

    def set_motion_state(self, vx_world: float, vy_world: float, omega: float) -> dict[str, Any]:
        """現在位置と姿勢を保ったまま、剛体速度と各輪速度を整合させる。"""
        values = (vx_world, vy_world, omega)
        if any(isinstance(value, bool) or not isinstance(value, (int, float))
               or not math.isfinite(float(value)) for value in values):
            raise ValueError("初期速度は有限の数値で指定してください")

        self.vx, self.vy, self.omega = map(float, values)
        self.ax = self.ay = self.alpha = 0.0
        body_vx, body_vy = self._body_from_world(self.vx, self.vy, self.yaw)
        self.target_vx = body_vx
        self.target_vy = body_vy
        self.target_omega = self.omega
        self.command_omega_reference = self.omega

        steering_limit = math.radians(self.config.steering_limit_deg)
        hysteresis = math.radians(self.config.angle_hysteresis_deg)
        targets = inverse_kinematics(body_vx, body_vy, self.omega, self._lever_positions)
        for wheel, (angle, speed) in zip(self._wheels, targets):
            chosen_angle, signed_speed = select_angle(
                angle, speed, 0.0, 0.0, steering_limit, hysteresis,
            )
            wheel["angle"] = chosen_angle
            wheel["target_angle"] = chosen_angle
            wheel["omega"] = signed_speed / self.config.wheel_radius
            wheel["target_speed"] = signed_speed
            wheel["integral"] = 0.0
            wheel["motor_rpm"] = wheel["omega"] * self.config.drive_ratio * 60.0 / _TWO_PI
            wheel["current"] = 0.0
            wheel["ff_current"] = wheel["derivative"] = 0.0
            wheel["previous_rpm"] = None
            wheel["previous_speed_target"] = signed_speed
            wheel["torque"] = 0.0
        return self.snapshot()

    @staticmethod
    def _body_from_world(vx: float, vy: float, yaw: float) -> tuple[float, float]:
        c, s = math.cos(yaw), math.sin(yaw)
        return c * vx + s * vy, -s * vx + c * vy

    @staticmethod
    def _world_from_body(vx: float, vy: float, yaw: float) -> tuple[float, float]:
        c, s = math.cos(yaw), math.sin(yaw)
        return c * vx - s * vy, s * vx + c * vy

    def _normal_loads(self, ax_body: float | None = None, ay_body: float | None = None) -> np.ndarray | None:
        cfg = self.config
        if ax_body is None or ay_body is None:
            ax_b, ay_b = self._body_from_world(self.ax, self.ay, self.yaw)
        else:
            ax_b, ay_b = ax_body, ay_body
        xs = np.asarray([p[0] for p in self.positions])
        ys = np.asarray([p[1] for p in self.positions])
        matrix = np.vstack((np.ones(4), xs, ys))
        rhs = np.asarray((
            cfg.mass * _G,
            cfg.mass * _G * cfg.cg_x - cfg.mass * cfg.cg_height * ax_b,
            cfg.mass * _G * cfg.cg_y - cfg.mass * cfg.cg_height * ay_b,
        ))
        active = list(range(4))
        solution = np.zeros(4)
        while active:
            partial, _, _, _ = np.linalg.lstsq(matrix[:, active], rhs, rcond=None)
            residual = matrix[:, active] @ partial - rhs
            tolerance = 1.0e-8 * max(1.0, float(np.linalg.norm(rhs)))
            if float(np.linalg.norm(residual)) > tolerance:
                return None
            minimum = int(np.argmin(partial))
            if partial[minimum] >= -tolerance:
                solution[active] = np.maximum(partial, 0.0)
                return solution
            del active[minimum]
        return None

    def _force_allocation(
        self,
        fx: float,
        fy: float,
        moment: float,
        normal_loads: Sequence[float] | None = None,
    ) -> np.ndarray:
        matrix = np.zeros((3, 8), dtype=float)
        for index, (x, y) in enumerate(self.positions):
            rx, ry = x - self.config.cg_x, y - self.config.cg_y
            matrix[0, 2 * index] = 1.0
            matrix[1, 2 * index + 1] = 1.0
            matrix[2, 2 * index] = -ry
            matrix[2, 2 * index + 1] = rx
        demand = np.asarray((fx, fy, moment))
        if normal_loads is None:
            return np.linalg.lstsq(matrix, demand, rcond=None)[0].reshape(4, 2)
        # sum(|Fi|^2/Ni) を最小化する荷重比例配分。並進時に軽い輪だけが
        # 先に摩擦限界へ達する、無荷重の最小二乗配分の人工的な制約を避ける。
        weights = np.repeat(np.maximum(np.asarray(normal_loads, dtype=float), 0.0), 2)
        weighted_transpose = weights[:, None] * matrix.T
        lagrange = np.linalg.lstsq(matrix @ weighted_transpose, demand, rcond=None)[0]
        return (weighted_transpose @ lagrange).reshape(4, 2)

    def _motor_current_limit(self, motor_rpm: float, direction: float) -> float:
        cfg = self.config
        limit = cfg.current_limit
        if motor_rpm * direction > 0.0:
            no_load = cfg.motor_no_load_rpm_24v * cfg.voltage / 24.0
            limit *= max(0.0, 1.0 - abs(motor_rpm) / no_load)
        return limit

    def _scale_is_feasible(self, scale: float, accel: tuple[float, float, float], angles: list[float]) -> bool:
        cfg = self.config
        candidate_loads = self._normal_loads(accel[0] * scale, accel[1] * scale)
        if candidate_loads is None:
            return False
        demand = np.asarray((
            cfg.mass * accel[0] * scale,
            cfg.mass * accel[1] * scale,
            cfg.yaw_inertia * accel[2] * scale,
        ))
        forces = self._force_allocation(
            float(demand[0]),
            float(demand[1]),
            float(demand[2]),
            candidate_loads,
        )
        resultant = np.asarray((
            float(np.sum(forces[:, 0])),
            float(np.sum(forces[:, 1])),
            sum(
                rx * force[1] - ry * force[0]
                for (rx, ry), force in zip(self._lever_positions, forces)
            ),
        ))
        tolerance = 1.0e-8 * max(1.0, float(np.linalg.norm(demand)))
        if float(np.linalg.norm(resultant - demand)) > tolerance:
            return False
        for index, force in enumerate(forces):
            normal = candidate_loads[index]
            if float(np.linalg.norm(force)) > cfg.mu * normal + 1.0e-10:
                return False
            longitudinal = abs(force[0] * math.cos(angles[index]) + force[1] * math.sin(angles[index]))
            wheel = self._wheels[index]
            rpm = wheel["omega"] * cfg.drive_ratio * 60.0 / _TWO_PI
            direction = math.copysign(1.0, force[0] * math.cos(angles[index]) + force[1] * math.sin(angles[index])) if longitudinal else 0.0
            current_limit = self._motor_current_limit(rpm, direction)
            drive_force = current_limit * cfg.motor_kt * cfg.drive_ratio * cfg.drive_efficiency / cfg.wheel_radius
            if longitudinal > drive_force + 1.0e-10:
                return False
        return True

    def _control_update(self) -> None:
        cfg = self.config
        self.limits = []
        for wheel in self._wheels:
            wheel["limits"] = []
        # Reference shaping is independent of measured translational speed.
        # It must not integrate tracking error into another velocity target.
        response = max(cfg.velocity_response, cfg.control_period)
        if self.command.frame == "world":
            command_vx, command_vy = self._body_from_world(self.command.vx, self.command.vy, self.yaw)
            requested_ax = (command_vx - self.target_vx) / response
            requested_ay = (command_vy - self.target_vy) / response
        else:
            command_vx, command_vy = self.command.vx, self.command.vy
            derivative_x = (command_vx - self.target_vx) / response
            derivative_y = (command_vy - self.target_vy) / response
            requested_ax = derivative_x - self.omega * self.target_vy
            requested_ay = derivative_y + self.omega * self.target_vx

        # Fixed translational caps are disabled; use friction, load transfer and motor limits.
        omega_reference = self.command.omega
        if self.command.target_yaw is not None:
            angle_error = (self.command.target_yaw - self.yaw + math.pi) % _TWO_PI - math.pi
            dead_zone = math.radians(cfg.yaw_dead_zone_deg)
            if abs(angle_error) < dead_zone:
                angle_error = 0.0
            else:
                angle_error -= math.copysign(dead_zone, angle_error)
            omega_reference = math.copysign(
                math.sqrt(2.0 * cfg.yaw_acceleration_limit * abs(angle_error)), angle_error
            ) if angle_error else 0.0
            if self.command.angular_velocity_limit is not None:
                omega_reference = max(-self.command.angular_velocity_limit,
                                      min(self.command.angular_velocity_limit, omega_reference))

            # G474_Orion_main の thetaControl() と同じく、立ち上がりだけを
            # 角加速度で制限し、停止側は残角度から求めた速度へ直接追従する。
            yaw_increment_limit = cfg.yaw_acceleration_limit * cfg.control_period
            if abs(angle_error) < math.radians(cfg.yaw_low_accel_zone_deg):
                yaw_increment_limit *= 0.5
            omega_difference = omega_reference - self.target_omega
            if (omega_difference * omega_reference > 0.0
                    and abs(omega_difference) > abs(self.target_omega) + yaw_increment_limit):
                omega_difference = max(-yaw_increment_limit,
                                       min(yaw_increment_limit, omega_difference))
            omega_reference = self.target_omega + omega_difference
        self.command_omega_reference = omega_reference
        omega_response = cfg.control_period if self.command.target_yaw is not None else response
        requested_alpha = (omega_reference - self.target_omega) / omega_response
        accel = (requested_ax, requested_ay, requested_alpha)

        # 物理加速度を回転座標上の速度微分へ戻して候補輪方向を作る。
        trial_vx = self.target_vx + (requested_ax + self.omega * self.target_vy) * cfg.control_period
        trial_vy = self.target_vy + (requested_ay - self.omega * self.target_vx) * cfg.control_period
        trial_omega = self.target_omega + requested_alpha * cfg.control_period
        trial_kinematics = inverse_kinematics(trial_vx, trial_vy, trial_omega, self._lever_positions)
        trial_angles: list[float] = []
        try:
            for index, (angle, speed) in enumerate(trial_kinematics):
                chosen, _ = select_angle(
                    angle, speed, self._wheels[index]["angle"], self._wheels[index]["target_angle"],
                    math.radians(cfg.steering_limit_deg), math.radians(cfg.angle_hysteresis_deg),
                )
                trial_angles.append(chosen)
        except ValueError:
            self.status = "model_invalid"
            self.limits.append("操舵範囲外")
            return

        if cfg.contact_model == "no_slip":
            limit = cfg.acceleration_limit
            if self.command.acceleration_limit is not None:
                limit = min(limit, self.command.acceleration_limit)
            magnitude = math.hypot(requested_ax, requested_ay)
            scale = min(1.0, limit / magnitude) if magnitude else 1.0
            scale = min(scale, cfg.yaw_acceleration_limit / abs(requested_alpha)) if requested_alpha else scale
            if scale < 1.0:
                self.limits.append("加速度制限")
        elif all(abs(value) < 1.0e-14 for value in accel):
            scale = 1.0
        else:
            low, high = 0.0, 1.0
            if self._scale_is_feasible(high, accel, trial_angles):
                low = high
            else:
                for _ in range(16):
                    middle = 0.5 * (low + high)
                    if self._scale_is_feasible(middle, accel, trial_angles):
                        low = middle
                    else:
                        high = middle
                self.limits.append("加速度制限")
            scale = low
        self.accel_scale = scale
        # 制限した参照速度の変化だけを積分する。追従誤差は各輪PIだけで扱う。
        target_dot_x = requested_ax * scale + self.omega * self.target_vy
        target_dot_y = requested_ay * scale - self.omega * self.target_vx
        self.target_vx += target_dot_x * cfg.control_period
        self.target_vy += target_dot_y * cfg.control_period
        self.target_omega += requested_alpha * scale * cfg.control_period

        targets = inverse_kinematics(self.target_vx, self.target_vy, self.target_omega, self._lever_positions)
        max_wheel_speed = (
            cfg.motor_no_load_rpm_24v * cfg.voltage / 24.0
            * _TWO_PI / 60.0 / cfg.drive_ratio * cfg.wheel_radius
        )
        peak = max((speed for _, speed in targets), default=0.0)
        speed_scale = min(1.0, max_wheel_speed / peak) if peak > 0.0 else 1.0
        if speed_scale < 1.0:
            self.limits.append("車輪速度制限")
            self.target_vx *= speed_scale
            self.target_vy *= speed_scale
            self.target_omega *= speed_scale
            targets = inverse_kinematics(self.target_vx, self.target_vy, self.target_omega, self._lever_positions)

        steering_limit = math.radians(cfg.steering_limit_deg)
        hysteresis = math.radians(cfg.angle_hysteresis_deg)
        for index, (angle, speed) in enumerate(targets):
            wheel = self._wheels[index]
            if speed <= 1.0e-12:
                chosen_angle, chosen_speed = wheel["target_angle"], 0.0
            else:
                try:
                    chosen_angle, chosen_speed = select_angle(
                        angle, speed, wheel["angle"], wheel["target_angle"], steering_limit, hysteresis
                    )
                except ValueError:
                    self.status = "model_invalid"
                    self.limits.append("操舵範囲外")
                    return
            wheel["target_angle"] = chosen_angle
            wheel["target_speed"] = chosen_speed

    def _update_steering_and_drive(self) -> None:
        cfg = self.config
        drive_due = self.time + 1e-12 >= self._next_drive_time
        if drive_due:
            self._next_drive_time += cfg.drive_period
        max_steering_rate = cfg.steering_motor_rpm / 60.0 * _TWO_PI * 4096.0 / cfg.steering_counts_per_turn
        steering_limit = math.radians(cfg.steering_limit_deg)
        response_fraction = -math.expm1(-cfg.dt / cfg.steering_tau)
        maximum_displacement = max_steering_rate * cfg.dt
        for wheel in self._wheels:
            error = wheel["target_angle"] - wheel["angle"]
            natural_displacement = error * response_fraction
            displacement = max(-maximum_displacement, min(maximum_displacement, natural_displacement))
            if abs(natural_displacement) > maximum_displacement:
                wheel["limits"].append("操舵速度制限")
            new_angle = wheel["angle"] + displacement
            wheel["angle"] = max(-steering_limit, min(steering_limit, new_angle))
            if wheel["angle"] != new_angle:
                wheel["limits"].append("操舵端")

            if drive_due:
                self._update_current(wheel)
            wheel["omega"] += wheel["torque"] / cfg.wheel_inertia * cfg.dt

    def _update_current(self, wheel: dict[str, Any]) -> None:
        cfg = self.config
        target = wheel["target_speed"] * math.cos(wheel["target_angle"] - wheel["angle"])
        speed = wheel["omega"] * cfg.wheel_radius
        rpm_per_m_s = cfg.drive_ratio * 60.0 / (_TWO_PI * cfg.wheel_radius)
        measured_rpm = speed * rpm_per_m_s
        dt = cfg.drive_period
        derivative = ff = 0.0
        if cfg.drive_controller == "scut":
            measured_rpm = round(measured_rpm)
            error = target * rpm_per_m_s - measured_rpm
            if abs(error) < 5.0:
                error = wheel["integral"] = 0.0
            proportional = 0.030 * error
            candidate = wheel["integral"] + 0.00030 * error * dt
            old = wheel["previous_rpm"]
            if old is not None:
                weight = 0.3 ** (1000.0 * dt)
                derivative = weight * wheel["derivative"] - (1.0 - weight) * 0.00005 * (measured_rpm - old) / dt
            wheel["previous_rpm"], wheel["derivative"] = measured_rpm, derivative
        elif cfg.drive_controller == "pi_ff":
            error = (target - speed) * rpm_per_m_s
            proportional = 0.00105 * error
            candidate = max(-0.25, min(0.25, wheel["integral"] + 0.002 * error * dt))
            target_rpm = target * rpm_per_m_s
            if target_rpm:
                ff = math.copysign(0.13 + 0.0000273 * abs(target_rpm), target_rpm)
            ff += cfg.acceleration_ff * (target - wheel["previous_speed_target"]) / dt
        else:
            error = target - speed
            proportional = cfg.wheel_kp * error
            candidate = wheel["integral"] + cfg.wheel_ki * error * dt
        wheel["previous_speed_target"] = target
        predicted = proportional + candidate + ff
        electric_limit = self._motor_current_limit(measured_rpm, predicted)
        limit = electric_limit
        friction_limit = math.inf
        if cfg.contact_model == "friction":
            friction_limit = cfg.mu * wheel["normal_force"] * cfg.wheel_radius / (
                cfg.motor_kt * cfg.drive_ratio * cfg.drive_efficiency)
            if friction_limit < limit:
                limit = friction_limit
        if -limit <= predicted <= limit or predicted * error < 0.0:
            wheel["integral"] = candidate
        raw = predicted if cfg.drive_controller == "legacy_pi" else proportional + wheel["integral"] + derivative + ff
        current = max(-limit, min(limit, raw))
        if current != raw:
            wheel["limits"].append("電流制限")
            if electric_limit < cfg.current_limit:
                wheel["limits"].append("無負荷速度制限")
            if friction_limit < electric_limit:
                wheel["limits"].append("摩擦相当電流制限")
        if cfg.drive_controller == "scut":
            current = math.trunc(current * 1000.0) / 1000.0
        wheel["current"], wheel["ff_current"] = current, ff
        wheel["torque"] = current * cfg.motor_kt * cfg.drive_ratio * cfg.drive_efficiency

    def _solve_contacts(self, body_vx: float, body_vy: float) -> tuple[float, float]:
        cfg = self.config
        velocity_x, velocity_y = body_vx, body_vy
        accumulated = [[0.0, 0.0] for _ in range(4)]
        axes: list[tuple[float, float]] = []
        for wheel in self._wheels:
            axes.append((math.cos(wheel["angle"]), math.sin(wheel["angle"])))

        for _ in range(cfg.contact_iterations):
            for index, ((rx, ry), wheel) in enumerate(zip(self._lever_positions, self._wheels)):
                lx, ly = axes[index]
                tx, ty = -ly, lx
                point_vx = velocity_x - self.omega * ry
                point_vy = velocity_y + self.omega * rx
                relative_long = point_vx * lx + point_vy * ly - cfg.wheel_radius * wheel["omega"]
                relative_lat = point_vx * tx + point_vy * ty
                cross_long = rx * ly - ry * lx
                cross_lat = rx * ty - ry * tx
                k_ll = (
                    1.0 / cfg.mass + cross_long * cross_long / cfg.yaw_inertia
                    + cfg.wheel_radius * cfg.wheel_radius / cfg.wheel_inertia
                )
                k_tt = 1.0 / cfg.mass + cross_lat * cross_lat / cfg.yaw_inertia
                k_lt = cross_long * cross_lat / cfg.yaw_inertia
                determinant = k_ll * k_tt - k_lt * k_lt
                delta_long = (-k_tt * relative_long + k_lt * relative_lat) / determinant
                delta_lat = (k_lt * relative_long - k_ll * relative_lat) / determinant
                candidate_long = accumulated[index][0] + delta_long
                candidate_lat = accumulated[index][1] + delta_lat
                normal = self._normal_forces[index]
                maximum = cfg.mu * normal * cfg.dt if cfg.contact_model == "friction" or normal <= 0 else math.inf
                magnitude = math.hypot(candidate_long, candidate_lat)
                if magnitude > maximum and magnitude > 0.0:
                    projection_scale = maximum / magnitude
                    candidate_long *= projection_scale
                    candidate_lat *= projection_scale
                applied_long = candidate_long - accumulated[index][0]
                applied_lat = candidate_lat - accumulated[index][1]

                # 円への射影と異方的有効質量の組合せでも、受動接触が運動
                # エネルギーを増やさない範囲まで更新量を縮める。
                linear_energy = relative_long * applied_long + relative_lat * applied_lat
                quadratic_energy = (
                    k_ll * applied_long * applied_long
                    + 2.0 * k_lt * applied_long * applied_lat
                    + k_tt * applied_lat * applied_lat
                )
                energy_change = linear_energy + 0.5 * quadratic_energy
                if energy_change > 1.0e-15:
                    if linear_energy >= 0.0 or quadratic_energy <= 0.0:
                        applied_long = applied_lat = 0.0
                    else:
                        dissipative_scale = min(1.0, -2.0 * linear_energy / quadratic_energy)
                        applied_long *= dissipative_scale
                        applied_lat *= dissipative_scale
                    candidate_long = accumulated[index][0] + applied_long
                    candidate_lat = accumulated[index][1] + applied_lat

                accumulated[index][0] = candidate_long
                accumulated[index][1] = candidate_lat
                impulse_x = lx * applied_long + tx * applied_lat
                impulse_y = ly * applied_long + ty * applied_lat
                velocity_x += impulse_x / cfg.mass
                velocity_y += impulse_y / cfg.mass
                self.omega += (rx * impulse_y - ry * impulse_x) / cfg.yaw_inertia
                wheel["omega"] -= cfg.wheel_radius * applied_long / cfg.wheel_inertia

        for index, wheel in enumerate(self._wheels):
            rx, ry = self._lever_positions[index]
            lx, ly = axes[index]
            tx, ty = -ly, lx
            point_vx = velocity_x - self.omega * ry
            point_vy = velocity_y + self.omega * rx
            wheel["slip_long"] = point_vx * lx + point_vy * ly - cfg.wheel_radius * wheel["omega"]
            wheel["slip_lat"] = point_vx * tx + point_vy * ty
            wheel["force_long"] = accumulated[index][0] / cfg.dt
            wheel["force_lat"] = accumulated[index][1] / cfg.dt
            maximum = cfg.mu * self._normal_forces[index] * cfg.dt
            wheel["friction_usage"] = math.hypot(*accumulated[index]) / maximum if maximum > 0.0 else 0.0
            if cfg.contact_model == "friction" and wheel["friction_usage"] >= 1.0 - 1.0e-9:
                wheel["limits"].append("摩擦円")
        return velocity_x, velocity_y

    def step(self, command: Command) -> dict[str, Any]:
        if not isinstance(command, Command):
            raise ValueError("command は Command である必要があります")
        if self.status != "running":
            return self.snapshot()
        self.command = command
        loads = self._normal_loads()
        if loads is None:
            self.status = "model_invalid"
            self.limits = ["支持多角形外"]
            return self.snapshot()
        self._normal_forces = loads
        for index, wheel in enumerate(self._wheels):
            wheel["normal_force"] = float(loads[index])

        if self.time + 1.0e-12 >= self._next_control_time:
            self._control_update()
            self._next_control_time += self.config.control_period
            if self.status != "running":
                return self.snapshot()

        old_vx, old_vy, old_omega = self.vx, self.vy, self.omega
        dt = self.config.dt
        self._update_steering_and_drive()
        body_vx, body_vy = self._body_from_world(self.vx, self.vy, self.yaw)
        body_vx, body_vy = self._solve_contacts(body_vx, body_vy)
        self.vx, self.vy = self._world_from_body(body_vx, body_vy, self.yaw)
        self.ax = (self.vx - old_vx) / dt
        self.ay = (self.vy - old_vy) / dt
        self.alpha = (self.omega - old_omega) / dt
        self.x += self.vx * dt
        self.y += self.vy * dt
        self.yaw += self.omega * dt
        odom_vx, odom_vy, odom_omega = self._odometry_velocity()
        world_vx, world_vy = self._world_from_body(odom_vx, odom_vy, self.odom_yaw)
        self.odom_x += world_vx * dt
        self.odom_y += world_vy * dt
        self.odom_yaw += odom_omega * dt
        self.time += dt
        return self.snapshot()

    def _odometry_velocity(self) -> tuple[float, float, float]:
        velocities = np.asarray([
            wheel["omega"] * self.config.wheel_radius * component
            for wheel in self._wheels for component in (math.cos(wheel["angle"]), math.sin(wheel["angle"]))
        ])
        return tuple(map(float, self._wheel_to_body @ velocities))

    def snapshot(self) -> dict[str, Any]:
        body_vx, body_vy = self._body_from_world(self.vx, self.vy, self.yaw)
        if self.command.frame == "world":
            command_vx, command_vy = self._body_from_world(self.command.vx, self.command.vy, self.yaw)
        else:
            command_vx, command_vy = self.command.vx, self.command.vy
        wheels = []
        for index, wheel in enumerate(self._wheels):
            wheels.append({
                "name": _WHEEL_NAMES[index],
                "x": float(self.positions[index][0]),
                "y": float(self.positions[index][1]),
                "angle": float(wheel["angle"]),
                "target_angle": float(wheel["target_angle"]),
                "speed": float(wheel["omega"] * self.config.wheel_radius),
                "target_speed": float(wheel["target_speed"]),
                "motor_rpm": float(wheel["omega"] * self.config.drive_ratio * 60.0 / _TWO_PI),
                "current": float(wheel["current"]),
                "ff_current": float(wheel["ff_current"]),
                "torque": float(wheel["torque"]),
                "drive_force": float(wheel["torque"] / self.config.wheel_radius),
                "normal_force": float(wheel["normal_force"]),
                "force_long": float(wheel["force_long"]),
                "force_lat": float(wheel["force_lat"]),
                "slip_long": float(wheel["slip_long"]),
                "slip_lat": float(wheel["slip_lat"]),
                "friction_usage": float(wheel["friction_usage"]),
                "limits": list(dict.fromkeys(wheel["limits"])),
            })
        odom_vx, odom_vy, odom_omega = self._odometry_velocity()
        return {
            "time": float(self.time), "x": float(self.x), "y": float(self.y), "yaw": float(self.yaw),
            "vx": float(self.vx), "vy": float(self.vy), "omega": float(self.omega),
            "body_vx": float(body_vx), "body_vy": float(body_vy),
            "odom_vx": float(odom_vx), "odom_vy": float(odom_vy), "odom_omega": float(odom_omega),
            "odom_x": self.odom_x, "odom_y": self.odom_y, "odom_yaw": self.odom_yaw,
            "ax": float(self.ax), "ay": float(self.ay), "alpha": float(self.alpha),
            "command_vx": float(command_vx), "command_vy": float(command_vy),
            "command_omega": float(self.command_omega_reference),
            "yaw_control": float(self.command.target_yaw is not None),
            "target_yaw": float(self.command.target_yaw if self.command.target_yaw is not None else self.yaw),
            "target_vx": float(self.target_vx), "target_vy": float(self.target_vy),
            "target_omega": float(self.target_omega), "accel_scale": float(self.accel_scale),
            "status": self.status,
            "limits": list(dict.fromkeys(self.limits + [item for wheel in wheels for item in wheel["limits"]])),
            "wheels": wheels,
        }


__all__ = ["Config", "Command", "Simulator", "inverse_kinematics", "select_angle"]
