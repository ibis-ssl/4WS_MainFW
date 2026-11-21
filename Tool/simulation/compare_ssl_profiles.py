"""SSL実試合の座標履歴と4WSシミュレーター軌道を時刻同期して比較する。"""

from __future__ import annotations

import argparse
from datetime import datetime
import csv
import json
import math
from pathlib import Path
import sys

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

plt.rcParams["font.family"] = ["Yu Gothic", "Meiryo", "DejaVu Sans"]

from chassis_sim.core import Config, Simulator
from chassis_sim.recorded_profiles import (
    RECORDED_PROFILE_DURATIONS,
    RECORDED_PROFILE_NAMES,
    recorded_profile_command,
    recorded_profile_initial_motion,
    recorded_profile_samples,
    recorded_profile_source_pose_samples,
)


def _wrap(values: np.ndarray) -> np.ndarray:
    return (values + math.pi) % (2.0 * math.pi) - math.pi


def compare_profile(name: str, config: Config) -> tuple[dict, list[dict[str, float]]]:
    """1プロファイルを計算し、元ログ時刻で補間した比較値を返す。"""
    if name not in RECORDED_PROFILE_NAMES:
        raise ValueError(f"未知のSSLプロファイル: {name}")
    source = recorded_profile_samples(name)
    source_coordinates = recorded_profile_source_pose_samples(name)
    simulator = Simulator(config)
    initial_vx, initial_vy, initial_omega = recorded_profile_initial_motion(name)
    simulator.set_motion_state(initial_vx, initial_vy, initial_omega)
    duration = RECORDED_PROFILE_DURATIONS[name]
    sim_time = [0.0]
    sim_x = [0.0]
    sim_y = [0.0]
    sim_yaw = [0.0]
    for _ in range(math.ceil(duration / config.dt - 1.0e-12)):
        state = simulator.step(recorded_profile_command(name, simulator.time))
        if state["status"] != "running":
            raise RuntimeError(f"{name}: {state['status']} ({state['limits']})")
        sim_time.append(float(state["time"]))
        sim_x.append(float(state["x"]))
        sim_y.append(float(state["y"]))
        sim_yaw.append(float(state["yaw"]))

    times = np.asarray([row["time_s"] for row in source])
    logged_x = np.asarray([row["logged_pose_x"] for row in source])
    logged_y = np.asarray([row["logged_pose_y"] for row in source])
    logged_yaw = np.asarray([row["logged_pose_yaw"] for row in source])
    compared_x = np.interp(times, sim_time, sim_x)
    compared_y = np.interp(times, sim_time, sim_y)
    compared_yaw = np.interp(times, sim_time, sim_yaw)
    position_error = np.hypot(compared_x - logged_x, compared_y - logged_y)
    yaw_error = np.abs(_wrap(compared_yaw - logged_yaw))

    def path_length(x: np.ndarray, y: np.ndarray) -> float:
        return float(np.sum(np.hypot(np.diff(x), np.diff(y))))

    metrics = {
        "profile": name,
        "duration_s": duration,
        "samples": len(source),
        "initial_vx_world_m_s": initial_vx,
        "initial_vy_world_m_s": initial_vy,
        "initial_omega_rad_s": initial_omega,
        "position_error_rmse_m": float(np.sqrt(np.mean(position_error ** 2))),
        "position_error_max_m": float(np.max(position_error)),
        "position_error_end_m": float(position_error[-1]),
        "yaw_error_rmse_rad": float(np.sqrt(np.mean(yaw_error ** 2))),
        "yaw_error_max_rad": float(np.max(yaw_error)),
        "logged_path_length_m": path_length(logged_x, logged_y),
        "simulated_path_length_m": path_length(compared_x, compared_y),
    }
    rows = []
    for index, time_s in enumerate(times):
        rows.append({
            "time_s": float(time_s),
            "logged_x": float(logged_x[index]), "logged_y": float(logged_y[index]),
            "logged_source_x": source_coordinates[index]["logged_source_x"],
            "logged_source_y": source_coordinates[index]["logged_source_y"],
            "simulated_x": float(compared_x[index]), "simulated_y": float(compared_y[index]),
            "position_error_m": float(position_error[index]),
            "logged_yaw": float(logged_yaw[index]), "simulated_yaw": float(compared_yaw[index]),
            "logged_source_yaw": source_coordinates[index]["logged_source_yaw"],
            "yaw_error_rad": float(yaw_error[index]),
        })
    return metrics, rows


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="SSL実試合軌道とシミュレーター軌道を比較する")
    parser.add_argument("--profile", action="append", choices=RECORDED_PROFILE_NAMES,
                        help="比較対象。複数指定可。省略時は全プロファイル")
    parser.add_argument("--config", type=Path, help="シミュレーター設定JSON")
    parser.add_argument("--output-root", type=Path,
                        default=Path("build/simulation/ssl_comparison"))
    args = parser.parse_args(argv)
    try:
        config = Config()
        if args.config:
            raw = json.loads(args.config.read_text(encoding="utf-8-sig"))
            config = Config.from_dict(raw.get("config", raw))
        names = tuple(dict.fromkeys(args.profile or RECORDED_PROFILE_NAMES))
        output = args.output_root / datetime.now().strftime("%Y%m%d_%H%M%S_%f")
        output.mkdir(parents=True)
        results = []
        all_rows = {}
        for name in names:
            metrics, rows = compare_profile(name, config)
            results.append(metrics)
            all_rows[name] = rows
            with (output / f"{name}.csv").open("w", newline="", encoding="utf-8") as destination:
                writer = csv.DictWriter(destination, fieldnames=rows[0])
                writer.writeheader()
                writer.writerows(rows)

        figure, axes = plt.subplots(len(names), 2, figsize=(13, 4 * len(names)),
                                    squeeze=False, constrained_layout=True)
        for row_index, (name, metrics) in enumerate(zip(names, results)):
            rows = all_rows[name]
            ax_path, ax_error = axes[row_index]
            ax_path.plot([row["logged_x"] for row in rows], [row["logged_y"] for row in rows],
                         color="tab:red", linestyle="--", label="実試合ログ")
            ax_path.plot([row["simulated_x"] for row in rows], [row["simulated_y"] for row in rows],
                         color="tab:blue", label="シミュレーター")
            ax_path.scatter([rows[0]["logged_x"]], [rows[0]["logged_y"]], color="black", s=18)
            ax_path.set_title(name)
            ax_path.set_xlabel("x [m]"); ax_path.set_ylabel("y [m]")
            ax_path.set_aspect("equal", adjustable="datalim"); ax_path.grid(alpha=.3); ax_path.legend()
            ax_error.plot([row["time_s"] for row in rows],
                          [row["position_error_m"] for row in rows], color="tab:purple")
            ax_error.set_title(f"位置差 RMS={metrics['position_error_rmse_m']:.3f} m")
            ax_error.set_xlabel("time [s]"); ax_error.set_ylabel("position error [m]")
            ax_error.grid(alpha=.3)
        figure.savefig(output / "trajectory_comparison.png", dpi=150)
        plt.close(figure)
        summary = {"config": config.to_dict(), "results": results}
        (output / "summary.json").write_text(
            json.dumps(summary, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
        )
        print(json.dumps({"directory": str(output), **summary}, ensure_ascii=False, indent=2))
        return 0
    except (OSError, ValueError, RuntimeError, json.JSONDecodeError) as error:
        print(f"エラー: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
