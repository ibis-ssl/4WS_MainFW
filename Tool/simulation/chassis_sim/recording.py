"""シミュレーション入力・状態・制約判定を保存し、同じ状態をGUIで再生する。"""
from dataclasses import asdict
from datetime import datetime
from pathlib import Path
import csv
import json
import math


MODEL_VERSION = 2
SCALARS = ('time', 'x', 'y', 'yaw', 'vx', 'vy', 'omega', 'body_vx',
           'body_vy', 'ax', 'ay', 'alpha', 'command_vx', 'command_vy',
           'command_omega', 'target_vx', 'target_vy', 'target_omega', 'accel_scale', 'target_yaw', 'yaw_control',
           'odom_vx', 'odom_vy', 'odom_omega', 'odom_x', 'odom_y', 'odom_yaw')
WHEEL_SCALARS = ('x', 'y', 'angle', 'target_angle', 'speed', 'target_speed',
                 'motor_rpm', 'current', 'ff_current', 'torque', 'drive_force', 'normal_force', 'force_long',
                 'force_lat', 'slip_long', 'slip_lat', 'friction_usage')
WHEEL_NAMES = ('FL', 'FR', 'RL', 'RR')
FIELDS = list(SCALARS) + ['status', 'limits'] + [
    f'{name}_{field}' for name in WHEEL_NAMES for field in (*WHEEL_SCALARS, 'limits')]


def _json(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False)
                    + '\n', encoding='utf-8')


class Recorder:
    def __init__(self, config, scenario='manual', root=None, detailed=False):
        self.config = config
        root = Path(root) if root else Path('build/simulation/chassis_sim')
        root.mkdir(parents=True, exist_ok=True)
        self.directory = root / datetime.now().strftime('%Y%m%d_%H%M%S_%f')
        self.directory.mkdir()
        self.period = config.dt if detailed else max(0.01, config.dt)
        _json(self.directory / 'config.json', {
            'model_version': MODEL_VERSION, 'scenario': scenario,
            'log_period': self.period, 'config': config.to_dict(),
            'assumptions': ['true_pose', 'planar_rigid_body', 'provisional_motor_kt',
                            'provisional_wheel_inertia', 'linear_speed_torque_envelope'],
        })
        self._csv_file = (self.directory / 'telemetry.csv').open('w', newline='', encoding='utf-8')
        self._csv = csv.DictWriter(self._csv_file, fieldnames=FIELDS)
        self._csv.writeheader()
        self._commands = (self.directory / 'commands.jsonl').open('w', encoding='utf-8')
        self._last_command = None
        self._last_event = None
        self._last_written = -math.inf
        self._last_row_position = None
        self._last = None
        self._closed = False
        self._rows = 0
        self._steps = 0
        self._violations = {}
        self._maxima = {key: 0.0 for key in ('speed_m_s', 'yaw_rate_rad_s', 'current_a',
                       'motor_rpm', 'friction_usage', 'tracking_speed_error_m_s',
                       'tracking_yaw_error_rad_s', 'steering_error_rad')}
        self._result = None

    def _event(self, value):
        self._commands.write(json.dumps(value, ensure_ascii=False, allow_nan=False) + '\n')

    def _write(self, snap):
        replacing = abs(snap['time'] - self._last_written) <= 1e-10
        if replacing and self._last_row_position is not None:
            # A model failure can change the state without advancing time.
            # Keep one authoritative sample per timestamp, including the terminal state.
            self._csv_file.seek(self._last_row_position)
            self._csv_file.truncate()
        self._last_row_position = self._csv_file.tell()
        row = {key: snap[key] for key in SCALARS}
        row.update(status=snap['status'], limits=json.dumps(snap['limits'], ensure_ascii=False))
        for wheel in snap['wheels']:
            for key in WHEEL_SCALARS:
                row[f"{wheel['name']}_{key}"] = wheel[key]
            row[f"{wheel['name']}_limits"] = json.dumps(wheel['limits'], ensure_ascii=False)
        self._csv.writerow(row)
        self._last_written = snap['time']
        if not replacing:
            self._rows += 1

    def _violation(self, key):
        self._violations[key] = self._violations.get(key, 0) + 1

    def record(self, command, snapshot):
        if self._closed:
            raise RuntimeError('ログは終了しています')
        cmd = asdict(command) if hasattr(command, '__dataclass_fields__') else dict(command)
        if cmd != self._last_command:
            # snapshot is the end of the step; the command was applied at its start.
            self._event({'time': max(0.0, snapshot['time'] - self.config.dt),
                         'type': 'command', **cmd})
            self._last_command = cmd
        event = (snapshot['status'], tuple(snapshot['limits']),
                 tuple(tuple(w['limits']) for w in snapshot['wheels']))
        if event != self._last_event:
            self._event({'time': snapshot['time'], 'type': 'state',
                         'status': event[0], 'limits': snapshot['limits'],
                         'wheel_limits': {w['name']: w['limits'] for w in snapshot['wheels']}})
            self._last_event = event
        previous = self._last
        self._last = snapshot
        self._steps += 1
        m = self._maxima
        m['speed_m_s'] = max(m['speed_m_s'], math.hypot(snapshot['vx'], snapshot['vy']))
        m['yaw_rate_rad_s'] = max(m['yaw_rate_rad_s'], abs(snapshot['omega']))
        m['tracking_speed_error_m_s'] = max(m['tracking_speed_error_m_s'], math.hypot(
            snapshot['command_vx'] - snapshot['body_vx'],
            snapshot['command_vy'] - snapshot['body_vy']))
        m['tracking_yaw_error_rad_s'] = max(m['tracking_yaw_error_rad_s'],
                                          abs(snapshot['command_omega'] - snapshot['omega']))
        if any(not math.isfinite(snapshot[key]) for key in SCALARS):
            self._violation('nonfinite_body')
        for w in snapshot['wheels']:
            for key, val in (('current_a', abs(w['current'])), ('motor_rpm', abs(w['motor_rpm'])),
                             ('friction_usage', w['friction_usage']),
                             ('steering_error_rad', abs(w['target_angle'] - w['angle']))):
                m[key] = max(m[key], val)
            if any(not math.isfinite(w[key]) for key in WHEEL_SCALARS):
                self._violation('nonfinite_wheel')
            if abs(w['current']) > self.config.current_limit + 1e-7:
                self._violation('current')
            if abs(w['angle']) > math.radians(self.config.steering_limit_deg) + 1e-7:
                self._violation('steering_angle')
            if abs(w['target_angle']) > math.radians(self.config.steering_limit_deg) + 1e-7:
                self._violation('steering_target')
            if previous and snapshot['time'] > previous['time'] + 1e-10:
                old = next(p for p in previous['wheels'] if p['name'] == w['name'])
                elapsed = snapshot['time'] - previous['time']
                rate_limit = (self.config.steering_motor_rpm / 60.0 * 2.0 * math.pi
                              * 4096.0 / self.config.steering_counts_per_turn)
                if abs(w['angle'] - old['angle']) / elapsed > rate_limit + 1e-6:
                    self._violation('steering_rate')
            speed_limit = (self.config.motor_no_load_rpm_24v * self.config.voltage / 24.0
                           * 2.0 * math.pi / 60.0 / self.config.drive_ratio * self.config.wheel_radius)
            if abs(w['target_speed']) > speed_limit + 1e-7:
                self._violation('wheel_speed_target')
            if w['normal_force'] < -1e-7:
                self._violation('negative_normal_force')
            if (self.config.contact_model == 'friction'
                    and math.hypot(w['force_long'], w['force_lat']) > self.config.mu * w['normal_force'] + 1e-6):
                self._violation('friction')
        if snapshot['time'] - self._last_written >= self.period - 1e-10:
            self._write(snapshot)

    def finish(self, reason=None):
        if self._closed:
            return self._result
        try:
            if self._last is not None:
                self._write(self._last)
            status = self._last['status'] if self._last else 'not_started'
            self._result = {
                'model_version': MODEL_VERSION,
                'completion': reason or ('completed' if status == 'running' else status),
                'simulated_seconds': self._last['time'] if self._last else 0.0,
                'steps_recorded': self._steps, 'telemetry_rows': self._rows,
                'constraint_violations': self._violations,
                'constraints_passed': not self._violations and status == 'running',
                'maxima': self._maxima,
                'note': '完走・制約検査は追従性能の合格や実機精度の保証ではありません。',
            }
            _json(self.directory / 'result.json', self._result)
            return self._result
        finally:
            self._csv_file.close()
            self._commands.close()
            self._closed = True


def load_replay(directory):
    directory = Path(directory)
    metadata = json.loads((directory / 'config.json').read_text(encoding='utf-8'))
    version = metadata.get('model_version')
    if version not in (1, MODEL_VERSION):
        raise ValueError('対応していないログモデル版です')
    snapshots = []
    with (directory / 'telemetry.csv').open(newline='', encoding='utf-8') as f:
        reader = csv.DictReader(f)
        optional = {'target_yaw', 'yaw_control', *(f'{name}_drive_force' for name in WHEEL_NAMES)}
        if version == 1:
            optional.update({*(key for key in SCALARS if key.startswith('odom_')),
                             *(f'{name}_ff_current' for name in WHEEL_NAMES)})
        if not (set(FIELDS) - optional).issubset(reader.fieldnames or []):
            raise ValueError('テレメトリ列が不足しています')
        for row in reader:
            snap = {key: float(row.get(key, 0.0)) for key in SCALARS}
            snap.update(status=row['status'], limits=json.loads(row['limits']), wheels=[])
            for name in WHEEL_NAMES:
                wheel = {key: float(row.get(f'{name}_{key}', 0.0)) for key in WHEEL_SCALARS}
                if f'{name}_drive_force' not in row:
                    wheel['drive_force'] = wheel['torque'] / metadata['config']['wheel_radius']
                wheel.update(name=name, limits=json.loads(row[f'{name}_limits']))
                snap['wheels'].append(wheel)
            values = [snap[key] for key in SCALARS]
            values.extend(w[key] for w in snap['wheels'] for key in WHEEL_SCALARS)
            if not all(math.isfinite(v) for v in values):
                raise ValueError('ログに非有限値があります')
            if snapshots and snap['time'] <= snapshots[-1]['time']:
                raise ValueError('ログ時刻が単調増加していません')
            snapshots.append(snap)
    if not snapshots:
        raise ValueError('ログに状態がありません')
    config = metadata['config']
    if version == 1:
        config = dict(config, wheel_positions=None, drive_controller='legacy_pi',
                      contact_model='friction', drive_period=config['dt'])
    return config, snapshots
