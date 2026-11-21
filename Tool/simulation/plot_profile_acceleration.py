"""標準・SSLプロファイルを同じ機体設定で実行し、加速度を比較する。"""

import argparse
from datetime import datetime
import json
import math
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
from matplotlib import font_manager, pyplot as plt
from matplotlib.lines import Line2D
import numpy as np

from chassis_sim.core import Config, Simulator
from chassis_sim.profiles import PROFILE_DURATION, PROFILE_NAMES
from chassis_sim.recorded_profiles import (
    RECORDED_PROFILE_DURATIONS,
    RECORDED_PROFILE_NAMES,
    recorded_profile_initial_motion,
)
from chassis_sim.recording import Recorder
from chassis_sim.scenarios import SCENARIOS, command_at


def simulate(name, config, output):
    sim = Simulator(config)
    if name in RECORDED_PROFILE_NAMES:
        sim.set_motion_state(*recorded_profile_initial_motion(name))
    duration = RECORDED_PROFILE_DURATIONS.get(name, PROFILE_DURATION)
    recorder = Recorder(config, name, output / name, detailed=True)
    rows = []
    recorder.record(command_at(name, 0.0), sim.snapshot())
    try:
        for _ in range(math.ceil(duration / config.dt - 1e-10)):
            command = command_at(name, sim.time)
            state = sim.step(command)
            recorder.record(command, state)
            if state["status"] != "running":
                break
            rows.append([state[key] for key in ("time", "vx", "vy", "ax", "ay")])
    except Exception:
        recorder.finish("error")
        raise
    result = recorder.finish()
    return np.asarray(rows).reshape(-1, 5), result, recorder.directory


def profile_series(rows, dt):
    # 床座標の加速度を約20 msで平均し、その時点の進行方向に射影する。
    width = max(1, round(0.020 / dt))
    if len(rows) < width:
        return np.empty((0, 4))
    average = np.full(width, 1.0 / width)
    t, vx, vy, ax, ay = [np.convolve(column, average, mode="valid") for column in rows.T]
    speed = np.hypot(vx, vy)
    denominator = np.where(speed >= 0.05, speed, np.nan)
    return np.column_stack((t, (vx * ax + vy * ay) / denominator,
                            (vx * ay - vy * ax) / denominator, np.hypot(ax, ay)))


def plot_group(names, series, results, config, path, title):
    fig, axes = plt.subplots(len(names), 1, figsize=(10.0, 2.8 + 1.45 * len(names)))
    colors = ("#1767a2", "#b84227", "#5c697c")
    labels = ("進行方向", "横方向（左が正）", "加速度の大きさ")
    peak = max((float(np.max(series[name][:, 3])) for name in names if len(series[name])), default=1.0)
    ymax = max(1.0, math.ceil(peak))
    fig.subplots_adjust(left=0.1, right=0.975, top=0.80 if len(names) == 3 else 0.83,
                        bottom=0.13 if len(names) == 3 else 0.10, hspace=0.53)
    fig.text(0.10, 0.965, title, fontsize=20, weight="bold", va="top")
    fig.text(0.10, 0.91, f"電流上限 {config.current_limit:g} A　摩擦係数 {config.mu:g}　{1 / config.drive_period:g} Hz速度制御",
             color="#475569", fontsize=10)
    fig.legend([Line2D([0], [0], color=color, ls=style) for color, style in zip(colors, ("-", "-", "--"))],
               labels, loc="upper left", bbox_to_anchor=(0.095, 0.895), ncol=3, frameon=False)
    for ax, name in zip(axes, names):
        values = series[name]
        for column, color, style in zip((1, 2, 3), colors, ("-", "-", "--")):
            ax.plot(values[:, 0], values[:, column], color=color, ls=style, lw=1.0)
        ax.axhline(0, color="#a2aec0", lw=0.7)
        ax.grid(color="#dce4ee", linewidth=0.6)
        ax.set_ylim(-ymax, ymax)
        ax.set_xlim(0, RECORDED_PROFILE_DURATIONS.get(name, PROFILE_DURATION))
        ax.spines[["right", "top"]].set_visible(False)
        suffix = "" if results[name]["completion"] == "completed" else "（途中終了）"
        ax.set_title(SCENARIOS[name] + suffix, loc="left", fontsize=10)
    fig.supylabel("車体加速度 [m/s²]", x=0.028)
    axes[-1].set_xlabel("シミュレーション時刻 [s]")
    fig.text(0.10, 0.033, "20 ms移動平均。車速0.05 m/s未満では、方向別の成分を表示しない。",
             color="#475569", fontsize=8)
    fig.savefig(path, dpi=160)
    plt.close(fig)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=Path("build/simulation") /
                        datetime.now().strftime("profile-acceleration-%Y%m%d-%H%M%S"))
    args = parser.parse_args()
    args.output.mkdir(parents=True)
    jp_font = Path("C:/Windows/Fonts/meiryo.ttc")
    if jp_font.is_file():
        font_manager.fontManager.addfont(jp_font)
        plt.rcParams["font.family"] = font_manager.FontProperties(fname=jp_font).get_name()
    plt.rcParams["axes.unicode_minus"] = False
    config = Config()
    series, results = {}, {}
    for name in (*PROFILE_NAMES, *RECORDED_PROFILE_NAMES):
        rows, result, directory = simulate(name, config, args.output)
        series[name] = profile_series(rows, config.dt)
        values = series[name]
        peak = float(np.max(values[:, 3])) if len(values) else None
        results[name] = dict(result, peak_acceleration_m_s2_20ms=peak,
                             log_directory=str(directory.relative_to(args.output)))
        print(name, result["completion"], f"{peak:.2f} m/s²" if peak is not None else "—", flush=True)
    plot_group(PROFILE_NAMES, series, results, config, args.output / "standard.png", "標準速度プロファイル")
    plot_group(RECORDED_PROFILE_NAMES, series, results, config, args.output / "ssl.png", "SSL実試合プロファイル")
    (args.output / "summary.json").write_text(json.dumps(results, ensure_ascii=False, indent=2) + "\n",
                                              encoding="utf-8")
    print(args.output.resolve())
    return 0 if all(result["constraints_passed"] for result in results.values()) else 1


if __name__ == "__main__":
    raise SystemExit(main())
