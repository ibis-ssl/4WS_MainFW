"""実速度に依存しない台形速度プロファイルと、その追従性能を評価する。"""
import math

from .core import Command


PROFILE_NAMES = ('profile_forward', 'profile_diagonal', 'profile_lateral')
PROFILE_DURATION = 6.0
# Time [s], signed travel speed [m/s]. Interpolate only between these fixed points.
PROFILE_POINTS = ((0.0, 0.0), (0.5, 0.0), (1.25, 3.0), (2.25, 3.0),
                  (3.0, 0.0), (3.5, 0.0), (4.0, -2.0), (4.75, -2.0),
                  (5.25, 0.0), (6.0, 0.0))


def profile_command(name, t):
    if name not in PROFILE_NAMES or not math.isfinite(t) or t < 0:
        raise ValueError('速度プロファイル名または時刻が不正です')
    speed = 0.0
    for (start, first), (end, last) in zip(PROFILE_POINTS, PROFILE_POINTS[1:]):
        if start <= t < end:
            speed = first + (last - first) * (t - start) / (end - start)
            break
    if name == 'profile_lateral':
        return Command(vy=speed)
    if name == 'profile_diagonal':
        return Command(vx=speed / math.sqrt(2.0), vy=speed / math.sqrt(2.0))
    return Command(vx=speed)


def tracking_metrics(name, snapshots):
    """評価基準は内部補正目標でなく、各snapshot時刻の固定プロファイル。"""
    rows = list(snapshots)
    if not rows:
        raise ValueError('評価する状態がありません')
    direction = ((0.0, 1.0) if name == 'profile_lateral' else
                 (math.sqrt(0.5), math.sqrt(0.5)) if name == 'profile_diagonal' else (1.0, 0.0))
    errors, overshoot, stop_errors, target_errors = [], [], [], []
    steady_errors = []
    for row in rows:
        ref = profile_command(name, row['time'])
        actual_x, actual_y = row['body_vx'], row['body_vy']
        errors.append(math.hypot(actual_x - ref.vx, actual_y - ref.vy))
        target_errors.append(math.hypot(row['target_vx'] - ref.vx, row['target_vy'] - ref.vy))
        projected = actual_x * direction[0] + actual_y * direction[1]
        t = row['time']
        if 1.25 <= t <= 2.25:
            overshoot.append(max(0.0, projected - 3.0))
        elif 4.0 <= t <= 4.75:
            overshoot.append(max(0.0, -projected - 2.0))
        if 1.75 <= t <= 2.25 or 4.4 <= t <= 4.75:
            steady_errors.append(errors[-1])
        if 3.3 <= t <= 3.5 or 5.55 <= t <= 6.0:
            stop_errors.append(math.hypot(actual_x, actual_y))
    result = {
        'profile': name, 'duration': rows[-1]['time'],
        'velocity_rmse_m_s': math.sqrt(sum(e * e for e in errors) / len(errors)),
        'maximum_velocity_error_m_s': max(errors),
        'plateau_overshoot_m_s': max(overshoot, default=0.0),
        'steady_state_max_error_m_s': max(steady_errors, default=0.0),
        'stop_residual_max_m_s': max(stop_errors, default=0.0),
        'reference_generation_max_error_m_s': max(target_errors),
    }
    result['tracking_passed'] = (rows[0]['time'] <= .01 and rows[-1]['time'] >= PROFILE_DURATION - 1e-6
                                 and result['velocity_rmse_m_s'] <= 0.10
                                 and result['maximum_velocity_error_m_s'] <= 0.25
                                 and result['plateau_overshoot_m_s'] <= 0.06
                                 and result['steady_state_max_error_m_s'] <= 0.03
                                 and result['stop_residual_max_m_s'] <= 0.03)
    return result
