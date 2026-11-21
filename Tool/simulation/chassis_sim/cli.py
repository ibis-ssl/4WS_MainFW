"""機体シミュレーターのGUI、再現可能なCLI試験、保存ログの再生を起動する。"""
import argparse
import json
import math
from pathlib import Path
import sys

from chassis_sim.core import Config, Simulator
from chassis_sim.recording import Recorder
from chassis_sim.scenarios import SCENARIOS, command_at


def run_headless(config, scenario, duration, log_root=None, detailed=False):
    if not math.isfinite(duration) or duration <= 0:
        raise ValueError('durationは正の有限値にしてください')
    sim = Simulator(config)
    recorder = Recorder(config, scenario, log_root, detailed)
    reason = None
    try:
        recorder.record(command_at(scenario, 0.0), sim.snapshot())
        for _ in range(math.ceil(duration / config.dt - 1e-10)):
            command = command_at(scenario, sim.time)
            snapshot = sim.step(command)
            recorder.record(command, snapshot)
            if snapshot['status'] != 'running':
                break
    except KeyboardInterrupt:
        reason = 'interrupted'
    except Exception:
        recorder.finish('error')
        raise
    result = recorder.finish(reason)
    return recorder.directory, result


def main(argv=None):
    parser = argparse.ArgumentParser(description='4輪独立操舵・駆動のオフラインシミュレーター')
    parser.add_argument('--headless', action='store_true', help='GUIを使わず実行')
    parser.add_argument('--scenario', choices=SCENARIOS, default='forward')
    parser.add_argument('--duration', type=float, default=6.0, help='計算時間 [s]')
    parser.add_argument('--config', type=Path, help='設定JSON（ログconfig.jsonも可）')
    parser.add_argument('--preset', choices=('main', 'steer-reference'), default='main', help='設定JSONを指定しない場合の初期設定')
    parser.add_argument('--log-root', type=Path)
    parser.add_argument('--detailed', action='store_true', help='全計算ステップを記録')
    parser.add_argument('--replay', type=Path, help='保存ログのディレクトリをGUIで再生')
    args = parser.parse_args(argv)
    if args.headless and args.replay:
        parser.error('--replayはGUI専用です')
    try:
        config = Config.steer_reference() if args.preset == 'steer-reference' else Config()
        if args.config:
            raw = json.loads(args.config.read_text(encoding='utf-8-sig'))
            if not isinstance(raw, dict):
                raise ValueError('設定JSONはオブジェクトにしてください')
            config = Config.from_dict(raw.get('config', raw))
        if not args.headless:
            from chassis_sim.gui import launch
            launch(replay=args.replay, config=config)
            return 0
        directory, result = run_headless(config, args.scenario, args.duration,
                                         args.log_root, args.detailed)
        print(json.dumps({'directory': str(directory), **result}, ensure_ascii=False, indent=2))
        return 0 if result['constraints_passed'] and result['completion'] == 'completed' else 1
    except (ValueError, OSError, json.JSONDecodeError) as error:
        print(f'エラー: {error}', file=sys.stderr)
        return 2


if __name__ == '__main__':
    raise SystemExit(main())
