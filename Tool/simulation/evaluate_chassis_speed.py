"""固定速度プロファイルのCLI試験、追従性能判定、比較グラフを保存する。"""
import argparse
from datetime import datetime
import hashlib
import importlib.util
import json
from pathlib import Path

from chassis_sim.core import Config
from chassis_sim.profiles import PROFILE_NAMES, PROFILE_DURATION, profile_command, tracking_metrics
from chassis_sim.recording import load_replay


def evaluate(config=None, root=None, baseline=None):
    config = config or Config()
    config.validate()
    root = Path(root) if root else Path('build/simulation/speed_tracking')
    directory = root / datetime.now().strftime('%Y%m%d_%H%M%S_%f')
    directory.mkdir(parents=True)
    spec = importlib.util.spec_from_file_location('_speed_profile_cli', Path(__file__).with_name('chassis_sim.py'))
    cli = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(cli)
    results, histories = [], {}
    for name in PROFILE_NAMES:
        run_directory, status = cli.run_headless(config, name, PROFILE_DURATION, directory, detailed=True)
        _, history = load_replay(run_directory)
        result = tracking_metrics(name, history)
        result.update(directory=str(run_directory.resolve()), constraints_passed=status['constraints_passed'])
        result['passed'] = result['tracking_passed'] and result['constraints_passed']
        (run_directory / 'tracking.json').write_text(
            json.dumps(result, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
        results.append(result)
        histories[name] = history
    summary = {
        'config': config.to_dict(), 'results': results,
        'passed': all(item['passed'] for item in results),
        'core_sha256': hashlib.sha256(Path(__file__).with_name('chassis_sim').joinpath('core.py').read_bytes()).hexdigest(),
        'reference': 'Fixed time-based velocity profile; errors use profile_command(t), not internal target.',
        'thresholds_m_s': {'rmse': .10, 'max_error': .25, 'plateau_overshoot': .06,
                           'steady_error': .03, 'stop_residual': .03},
    }
    (directory / 'summary.json').write_text(json.dumps(summary, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    _plot(directory, histories, baseline)
    return directory, summary


def _plot(directory, histories, baseline):
    import matplotlib
    matplotlib.use('Agg')
    from matplotlib import pyplot as plt
    import math

    previous = {}
    if baseline:
        metadata = json.loads(Path(baseline).read_text(encoding='utf-8'))
        for item in metadata['results']:
            _, previous[item['profile']] = load_replay(item['directory'])
    figure, axes = plt.subplots(3, 2, figsize=(12, 9), sharex=True, layout='constrained')
    for index, name in enumerate(PROFILE_NAMES):
        rows = histories[name]
        dx, dy = ((0, 1) if name == 'profile_lateral' else
                  (math.sqrt(.5), math.sqrt(.5)) if name == 'profile_diagonal' else (1, 0))
        times = [r['time'] for r in rows]
        target = [profile_command(name, t) for t in times]
        reference = [c.vx * dx + c.vy * dy for c in target]
        actual = [r['body_vx'] * dx + r['body_vy'] * dy for r in rows]
        internal = [r['target_vx'] * dx + r['target_vy'] * dy for r in rows]
        ax, error_ax = axes[index]
        ax.plot(times, reference, 'k--', label='Fixed reference', linewidth=1.2)
        ax.plot(times, actual, color='tab:blue', label='Tuned actual', linewidth=1)
        ax.plot(times, internal, color='tab:orange', linestyle=':', label='Internal target', linewidth=.8)
        error_ax.plot(times, [math.hypot(r['body_vx']-c.vx,r['body_vy']-c.vy)
                              for r,c in zip(rows,target)], color='tab:blue', label='Tuned error')
        if name in previous:
            old = previous[name]
            ax.plot([r['time'] for r in old], [r['body_vx']*dx+r['body_vy']*dy for r in old],
                    color='tab:red', alpha=.65, label='Before actual', linewidth=.8)
            old_targets = [profile_command(name,r['time']) for r in old]
            error_ax.plot([r['time'] for r in old],
                          [math.hypot(r['body_vx']-c.vx,r['body_vy']-c.vy) for r,c in zip(old,old_targets)],
                          color='tab:red', alpha=.65, label='Before error', linewidth=.8)
        ax.set_title(name.removeprefix('profile_').capitalize())
        ax.set_ylabel('Signed speed [m/s]')
        error_ax.set_ylabel('Velocity vector error [m/s]')
        for plot in (ax,error_ax):
            plot.grid(alpha=.25)
            plot.set_xlim(0,PROFILE_DURATION)
            plot.legend(fontsize=7,loc='upper right')
    axes[-1,0].set_xlabel('Time [s]')
    axes[-1,1].set_xlabel('Time [s]')
    figure.savefig(directory / 'tracking.png', dpi=150)
    plt.close(figure)


def main(argv=None):
    parser = argparse.ArgumentParser(description='固定速度プロファイルの追従性を評価')
    parser.add_argument('--config', type=Path)
    parser.add_argument('--output-root', type=Path)
    parser.add_argument('--baseline', type=Path, help='比較用のbaseline.json（任意）')
    args = parser.parse_args(argv)
    try:
        config = Config()
        if args.config:
            raw = json.loads(args.config.read_text(encoding='utf-8-sig'))
            if not isinstance(raw,dict):
                raise ValueError('設定はJSONオブジェクトにしてください')
            config = Config.from_dict(raw.get('config',raw))
        directory, summary = evaluate(config, args.output_root, args.baseline)
    except (ValueError,OSError) as error:
        parser.exit(2,f'評価エラー: {error}\n')
    print(json.dumps({'directory':str(directory),**summary},ensure_ascii=False,indent=2))
    return 0 if summary['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
