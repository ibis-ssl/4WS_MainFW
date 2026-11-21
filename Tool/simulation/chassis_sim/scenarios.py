"""機体シミュレーションの試験入力をシミュレーション時刻だけから決定する。"""
import math

from .core import Command
from .profiles import PROFILE_NAMES, profile_command
from .recorded_profiles import (
    RECORDED_PROFILE_DESCRIPTIONS,
    RECORDED_PROFILE_NAMES,
    recorded_profile_command,
)


SCENARIOS = {
    'idle': '停止保持',
    'forward': '前進',
    'lateral': '左へ平行移動',
    'diagonal': '左前へ斜め移動',
    'spin': 'その場旋回',
    'heading_step': '機体姿勢：0→90→−90度',
    'heading_moving': '世界座標で前進しながら姿勢変更',
    'heading_wrap': '機体姿勢：±180度境界通過',
    'circle': '円運動',
    'circle_fixed_yaw': '姿勢固定で進行方向だけを回す円運動',
    'direction_change': '1秒ごとに移動方向変更',
    'reversal': '前進から後退',
    'combined': '並進と旋回',
    'steering_boundary': '移動方向を連続回転',
    'acceleration': '上限を超える速度要求と反転',
    'profile_forward': '速度追従評価：前後台形プロファイル',
    'profile_diagonal': '速度追従評価：斜め台形プロファイル',
    'profile_lateral': '速度追従評価：左右台形プロファイル',
}
SCENARIOS.update(RECORDED_PROFILE_DESCRIPTIONS)


def command_at(name, t):
    if name not in SCENARIOS:
        raise ValueError(f'未知のシナリオ: {name}')
    if not math.isfinite(t) or t < 0:
        raise ValueError('時刻は有限の非負値にしてください')
    if name in PROFILE_NAMES:
        return profile_command(name, t)
    if name in RECORDED_PROFILE_NAMES:
        return recorded_profile_command(name, t)
    if t < 0.2 or name == 'idle':
        return Command()
    t -= 0.2
    if name in ('heading_step', 'heading_moving', 'heading_wrap'):
        degrees = (170.0 if t < 3.0 else -170.0) if name == 'heading_wrap' else (0.0 if t < 1.0 else 90.0 if t < 4.0 else -90.0)
        return Command(vx=0.5 if name == 'heading_moving' else 0.0, frame='world',
                       target_yaw=math.radians(degrees), angular_velocity_limit=10.0)
    if name == 'forward':
        return Command(vx=1.0)
    if name == 'lateral':
        return Command(vy=0.7)
    if name == 'diagonal':
        return Command(vx=math.sqrt(0.5), vy=math.sqrt(0.5))
    if name == 'spin':
        return Command(omega=5.0)
    if name == 'circle':
        return Command(vx=1.0, omega=1.5)
    if name == 'circle_fixed_yaw':
        angle = 0.8 * t
        return Command(vx=0.7 * math.cos(angle), vy=0.7 * math.sin(angle),
                       frame='world', target_yaw=0.0)
    if name == 'direction_change':
        angle = (int(t) % 4) * math.pi / 2
        return Command(vx=math.cos(angle), vy=math.sin(angle))
    if name == 'reversal':
        return Command(vx=0.8 if t < 2.0 else -0.8)
    if name == 'combined':
        return Command(vx=1.0, vy=0.5, omega=3.0)
    if name == 'steering_boundary':
        angle = math.radians(150.0 + t * 90.0)
        return Command(vx=0.7 * math.cos(angle), vy=0.7 * math.sin(angle))
    return Command(vx=8.0 if t < 3.0 else -8.0)
