"""圧縮MCAPのRoboCup SSL試合ログから、再配布可能な車体指令プロファイルを生成する。"""

from __future__ import annotations

import argparse
import csv
from dataclasses import dataclass
import json
import math
from pathlib import Path
import sys


@dataclass(frozen=True)
class Selection:
    name: str
    robot_id: int
    start_s: float
    end_s: float
    description: str


SELECTIONS = (
    Selection("ssl_inplay_robot8", 8, 65.296908799, 71.296908799,
              "SSL実試合: INPLAY開始・複数方向への加速・4 m/s到達"),
    Selection("ssl_heading_robot5", 5, 209.137921978, 215.137921978,
              "SSL実試合: 高速斜め移動と大きな姿勢変更"),
    Selection("ssl_direction_change_robot2", 2, 513.200208833, 519.200208833,
              "SSL実試合: 4 m/s級の直角方向転換"),
    Selection("ssl_high_speed_robot4", 4, 694.207413412, 700.207413412,
              "SSL実試合: 4 m/s級の高速斜め移動"),
    Selection("ssl_endgame_robot3", 3, 1225.310894027, 1231.310894027,
              "SSL実試合: 試合終盤の4 m/s級高速移動"),
)


def rotate(x: float, y: float, angle: float) -> tuple[float, float]:
    cosine, sine = math.cos(angle), math.sin(angle)
    return cosine * x - sine * y, sine * x + cosine * y


def wrap(angle: float) -> float:
    return (angle + math.pi) % (2.0 * math.pi) - math.pi


def extract(source: Path, metadata_path: Path, output: Path) -> dict:
    try:
        import yaml
        import zstandard
        from mcap.reader import make_reader
        from mcap_ros2.decoder import DecoderFactory
    except ImportError as error:
        raise RuntimeError("requirements-rosbag-profile.txtをインストールしてください") from error

    metadata = yaml.safe_load(metadata_path.read_text(encoding="utf-8"))["rosbag2_bagfile_information"]
    bag_start_ns = int(metadata["starting_time"]["nanoseconds_since_epoch"])
    collected: dict[str, list[dict[str, float]]] = {item.name: [] for item in SELECTIONS}
    last_end = max(item.end_s for item in SELECTIONS)

    with source.open("rb") as compressed:
        with zstandard.ZstdDecompressor().stream_reader(compressed) as stream:
            reader = make_reader(stream, decoder_factories=[DecoderFactory()])
            for _, channel, message, root in reader.iter_decoded_messages(topics=["/robot_commands"]):
                if channel.topic != "/robot_commands":
                    continue
                bag_time = (message.log_time - bag_start_ns) * 1.0e-9
                if bag_time > last_end:
                    break
                for selection in SELECTIONS:
                    if not selection.start_s <= bag_time <= selection.end_s:
                        continue
                    for command in root.robot_commands:
                        if command.robot_id != selection.robot_id or not command.polar_velocity_target_mode:
                            continue
                        polar = command.polar_velocity_target_mode[0]
                        speed, direction = float(polar.target_velocity_r), float(polar.target_velocity_theta)
                        collected[selection.name].append({
                            "bag_time_s": bag_time,
                            "target_vx_world": speed * math.cos(direction),
                            "target_vy_world": speed * math.sin(direction),
                            "target_yaw": float(command.target_theta),
                            "logged_pose_x": float(command.current_pose.x),
                            "logged_pose_y": float(command.current_pose.y),
                            "logged_pose_yaw": float(command.current_pose.theta),
                            "logged_vx_world": float(command.current_velocity.x),
                            "logged_vy_world": float(command.current_velocity.y),
                            "angular_velocity_limit_rad_s": float(command.omega_limit),
                        })
                        break

    output.mkdir(parents=True, exist_ok=True)
    profiles = []
    columns = ("time_s", "target_vx_world", "target_vy_world", "target_yaw",
               "angular_velocity_limit_rad_s",
               "logged_pose_x", "logged_pose_y", "logged_pose_yaw",
               "logged_vx_world", "logged_vy_world")
    for selection in SELECTIONS:
        source_rows = collected[selection.name]
        if len(source_rows) < 2:
            raise RuntimeError(f"{selection.name} のサンプルが不足しています")
        initial = source_rows[0]
        initial_yaw = initial["logged_pose_yaw"]
        normalized = []
        for row in source_rows:
            target_vx, target_vy = rotate(row["target_vx_world"], row["target_vy_world"], -initial_yaw)
            pose_x, pose_y = rotate(row["logged_pose_x"] - initial["logged_pose_x"],
                                    row["logged_pose_y"] - initial["logged_pose_y"], -initial_yaw)
            logged_vx, logged_vy = rotate(row["logged_vx_world"], row["logged_vy_world"], -initial_yaw)
            normalized.append({
                "time_s": row["bag_time_s"] - selection.start_s,
                "target_vx_world": target_vx, "target_vy_world": target_vy,
                "target_yaw": wrap(row["target_yaw"] - initial_yaw),
                "angular_velocity_limit_rad_s": row["angular_velocity_limit_rad_s"],
                "logged_pose_x": pose_x, "logged_pose_y": pose_y,
                "logged_pose_yaw": wrap(row["logged_pose_yaw"] - initial_yaw),
                "logged_vx_world": logged_vx, "logged_vy_world": logged_vy,
            })
        normalized[0]["time_s"] = 0.0
        filename = f"{selection.name}.csv"
        with (output / filename).open("w", newline="", encoding="utf-8") as destination:
            writer = csv.DictWriter(destination, fieldnames=columns)
            writer.writeheader()
            writer.writerows(normalized)
        intervals = [normalized[i]["time_s"] - normalized[i - 1]["time_s"]
                     for i in range(1, len(normalized))]
        profiles.append({
            "name": selection.name, "file": filename, "description": selection.description,
            "robot_id": selection.robot_id, "source_window_s": [selection.start_s, selection.end_s],
            "duration_s": selection.end_s - selection.start_s, "samples": len(normalized),
            "sample_rate_hz": (len(intervals) / sum(intervals)),
            "initial_log_pose": {"x": initial["logged_pose_x"], "y": initial["logged_pose_y"],
                                 "yaw": initial_yaw},
            "coordinate_normalization": "初期yawを0、初期位置を原点としてフィールド座標を回転・平行移動",
            "acceleration_limit_m_s2": 3.0,
            "acceleration_limit_source": "G474_Orion_main setTargetAccel()のフォールバック値",
            "angular_velocity_limit_range_rad_s": [
                min(row["angular_velocity_limit_rad_s"] for row in source_rows),
                max(row["angular_velocity_limit_rad_s"] for row in source_rows),
            ],
        })
    manifest = {
        "format": "ssl_robot_command_profiles", "source_start_ns": bag_start_ns,
        "source_file": source.name, "source_topic": "/robot_commands",
        "source_message_type": "crane_msgs/msg/RobotCommands",
        "playback": "62.5 Hz前後の原指令をゼロ次ホールド。並進加速度と目標角速度は機体側で生成",
        "profiles": profiles,
    }
    (output / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )
    return manifest


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="SSL rosbagから車体指令プロファイルを切り出す")
    parser.add_argument("--source", type=Path,
                        default=Path.home() / "Downloads" / "rosbag_vstraps" / "log.mcap.zstd")
    parser.add_argument("--metadata", type=Path,
                        default=Path.home() / "Downloads" / "rosbag_vstraps" / "metadata.yaml")
    parser.add_argument("--output", type=Path,
                        default=Path(__file__).with_name("chassis_sim") / "profile_data")
    args = parser.parse_args(argv)
    try:
        manifest = extract(args.source, args.metadata, args.output)
        print(json.dumps({"output": str(args.output), "profiles": [
            {"name": item["name"], "samples": item["samples"]} for item in manifest["profiles"]
        ]}, ensure_ascii=False, indent=2))
        return 0
    except (OSError, ValueError, RuntimeError, KeyError) as error:
        print(f"エラー: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
