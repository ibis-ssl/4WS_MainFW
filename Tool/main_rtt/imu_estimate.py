"""静止初期化後の姿勢と、IMUの取り付け位置から機体重心の加速度を推定する。"""

from dataclasses import dataclass
import math


GRAVITY = 9.80665
SAMPLE_PERIOD = .002
IMU_POSITION_M = (.050, .055, .090)
CG_HEIGHT_M = .030
LEVER_ARM = (*IMU_POSITION_M[:2], IMU_POSITION_M[2] - CG_HEIGHT_M)
AXES = ("+X", "-X", "+Y", "-Y", "+Z", "-Z")
CALIBRATION_SAMPLES = 250
ALPHA_WEIGHT = 1.0 - math.exp(-2 * math.pi * 25 * SAMPLE_PERIOD)
HORIZONTAL_CUTOFF_HZ = 10


def cross(a, b):
    ax, ay, az = a
    bx, by, bz = b
    return ay * bz - az * by, az * bx - ax * bz, ax * by - ay * bx


def sensor_to_body(axes):
    """機体の前・左・上それぞれに対応するセンサー軸を検証する。"""
    basis = tuple(tuple((1 if name[0] == "+" else -1) if name[1] == axis else 0
                        for axis in "XYZ") for name in axes)
    if cross(basis[0], basis[1]) != basis[2] or math.hypot(*basis[2]) != 1:
        raise ValueError("前・左・上には、互いに直交する右手系のセンサー軸を指定してください")
    return basis


def rotate_to_body(vector, basis):
    return tuple(sum(a * b for a, b in zip(vector, direction)) for direction in basis)


def multiply(q, p):
    w, x, y, z = q
    a, b, c, d = p
    return (w*a - x*b - y*c - z*d, w*b + x*a + y*d - z*c,
            w*c - x*d + y*a + z*b, w*d + x*c - y*b + z*a)


@dataclass(frozen=True)
class Estimate:
    attitude: tuple[float, float, float]
    acceleration: tuple[float, float, float] | None

    def horizontal_acceleration(self):
        if self.acceleration is None:
            return None
        # ヨーを除いた回転で水平化し、現在の機体前方・左方を表示軸とする。
        roll, pitch = map(math.radians, self.attitude[:2])
        x, y, z = self.acceleration
        return (math.cos(pitch) * x + math.sin(pitch) * (math.sin(roll) * y + math.cos(roll) * z),
                math.cos(roll) * y - math.sin(roll) * z)


class HorizontalLowPass:
    """500 Hzの2軸水平加速度を2次Butterworthで平滑化する。"""

    def __init__(self):
        k = math.tan(math.pi * HORIZONTAL_CUTOFF_HZ * SAMPLE_PERIOD)
        norm = 1 + math.sqrt(2) * k + k*k
        self.b = k*k / norm
        self.a1 = 2 * (k*k - 1) / norm
        self.a2 = (1 - math.sqrt(2) * k + k*k) / norm
        self.previous = None

    def update(self, value):
        if value is None:
            self.previous = None
            return None
        if self.previous is None:
            self.previous = (value, value, value, value)
            return value
        x1, x2, y1, y2 = self.previous
        output = tuple(self.b * (x + 2 * p + q) - self.a1 * a - self.a2 * b
                       for x, p, q, a, b in zip(value, x1, x2, y1, y2))
        self.previous = (value, x1, output, y1)
        return output


class ImuEstimate:
    def __init__(self, basis, lever_arm=LEVER_ARM):
        self.basis = basis
        self.lever_arm = lever_arm
        self.recalibrate()

    def recalibrate(self):
        self.calibration = []
        self.first_force = None
        self.orientation = None
        self.message = "静止初期化中"

    def invalidate(self, message):
        self.orientation = None
        self.calibration = None
        self.message = message

    def calibrate(self, force, rate):
        if self.calibration is None:
            return
        if self.first_force is None:
            self.first_force = force
        changed = math.dist(force, self.first_force) > .45
        if abs(math.hypot(*force) - GRAVITY) > .6 or math.hypot(*rate) > math.radians(3) or changed:
            self.calibration.clear()
            self.first_force = None
            self.message = "静止待ち"
            return
        self.calibration.append(force + rate)
        self.message = f"静止初期化中 {len(self.calibration)}/{CALIBRATION_SAMPLES}"
        if len(self.calibration) < CALIBRATION_SAMPLES:
            return
        average = tuple(sum(column) / CALIBRATION_SAMPLES for column in zip(*self.calibration))
        ax, ay, az = average[:3]
        # 姿勢を決めた静止時の比力に残る大きさのずれを、センサーの零点として扱う。
        bias_ratio = 1.0 - GRAVITY / math.hypot(ax, ay, az)
        self.accel_bias = tuple(value * bias_ratio for value in (ax, ay, az))
        roll = math.atan2(ay, az) / 2
        pitch = math.atan2(-ax, math.hypot(ay, az)) / 2
        cr, sr, cp, sp = math.cos(roll), math.sin(roll), math.cos(pitch), math.sin(pitch)
        self.orientation = (cr*cp, sr*cp, cr*sp, -sr*sp)
        self.bias = average[3:]
        self.rate = self.alpha = (0.0, 0.0, 0.0)
        self.yaw = 0.0
        self.calibration = None

    def update(self, force, rate_dps, *, accel_clipped=False, gyro_clipped=False):
        if gyro_clipped:
            self.invalidate("角速度が飽和 · 静止再校正が必要")
            return None
        force = rotate_to_body(force, self.basis)
        rate = rotate_to_body(tuple(map(math.radians, rate_dps)), self.basis)
        if self.orientation is None:
            if not accel_clipped:
                self.calibrate(force, rate)
            if self.orientation is None:
                return None

        omega = tuple(value - bias for value, bias in zip(rate, self.bias))
        average_rate = tuple((current + previous) / 2 for current, previous in zip(omega, self.rate))
        magnitude = math.hypot(*average_rate)
        if magnitude:
            half_angle = magnitude * SAMPLE_PERIOD / 2
            increment = (math.cos(half_angle), *(v * math.sin(half_angle) / magnitude for v in average_rate))
            q = multiply(self.orientation, increment)
            length = math.hypot(*q)
            self.orientation = tuple(v / length for v in q)
        self.alpha = tuple(filtered + ALPHA_WEIGHT * ((current - previous) / SAMPLE_PERIOD - filtered)
                           for current, previous, filtered in zip(omega, self.rate, self.alpha))
        self.rate = omega

        w, x, y, z = self.orientation
        # 機体座標に射影した鉛直上向き。静止時の比力から差し引く。
        up = (2*(x*z - w*y), 2*(y*z + w*x), 1 - 2*(x*x + y*y))
        roll = math.atan2(up[1], up[2])
        pitch = math.asin(max(-1.0, min(1.0, -up[0])))
        yaw = math.atan2(2*(w*z + x*y), 1 - 2*(y*y + z*z))
        self.yaw += math.remainder(yaw - self.yaw, math.tau)
        tangent = cross(self.alpha, self.lever_arm)
        radial = cross(omega, cross(omega, self.lever_arm))
        corrected = tuple(f - b - GRAVITY*u - t - r
                          for f, b, u, t, r in zip(force, self.accel_bias, up, tangent, radial))
        self.message = "加速度が飽和" if accel_clipped else "姿勢推定中（静止時を基準）"
        return Estimate(tuple(map(math.degrees, (roll, pitch, self.yaw))), None if accel_clipped else corrected)
