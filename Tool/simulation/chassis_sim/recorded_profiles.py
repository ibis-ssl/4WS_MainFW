"""RoboCup SSL実試合から切り出した車体指令プロファイルを読み込み、時刻に応じて再生する。"""

from __future__ import annotations

from bisect import bisect_right
import csv
import json
import math
from pathlib import Path
from statistics import median

from .core import Command


_DATA_DIRECTORY = Path(__file__).with_name("profile_data")
_MANIFEST_PATH = _DATA_DIRECTORY / "manifest.json"


def _read_manifest() -> dict:
    if not _MANIFEST_PATH.exists():
        return {"profiles": []}
    data = json.loads(_MANIFEST_PATH.read_text(encoding="utf-8"))
    if not isinstance(data, dict) or not isinstance(data.get("profiles"), list):
        raise ValueError("記録プロファイルのmanifestが不正です")
    return data


_MANIFEST = _read_manifest()
RECORDED_PROFILE_NAMES = tuple(item["name"] for item in _MANIFEST["profiles"])
RECORDED_PROFILE_DESCRIPTIONS = {
    item["name"]: item["description"] for item in _MANIFEST["profiles"]
}
RECORDED_PROFILE_DURATIONS = {
    item["name"]: float(item["duration_s"]) for item in _MANIFEST["profiles"]
}
_PROFILE_META = {item["name"]: item for item in _MANIFEST["profiles"]}
_CACHE: dict[str, tuple[list[float], list[tuple[float, ...]]]] = {}


def _load(name: str) -> tuple[list[float], list[tuple[float, ...]]]:
    if name not in _PROFILE_META:
        raise ValueError(f"未知の記録プロファイル: {name}")
    if name in _CACHE:
        return _CACHE[name]
    path = _DATA_DIRECTORY / _PROFILE_META[name]["file"]
    times: list[float] = []
    rows: list[tuple[float, ...]] = []
    with path.open(newline="", encoding="utf-8") as source:
        for row in csv.DictReader(source):
            values = (
                float(row["target_vx_world"]), float(row["target_vy_world"]),
                float(row["target_yaw"]), float(row["angular_velocity_limit_rad_s"]),
                float(row["logged_pose_x"]),
                float(row["logged_pose_y"]), float(row["logged_pose_yaw"]),
                float(row["logged_vx_world"]), float(row["logged_vy_world"]),
            )
            sample_time = float(row["time_s"])
            if not math.isfinite(sample_time) or not all(math.isfinite(v) for v in values):
                raise ValueError(f"{path.name} に非有限値があります")
            if times and sample_time <= times[-1]:
                raise ValueError(f"{path.name} の時刻が単調増加していません")
            times.append(sample_time)
            rows.append(values)
    if not rows or times[0] != 0.0:
        raise ValueError(f"{path.name} は時刻0のサンプルから開始する必要があります")
    _CACHE[name] = times, rows
    return times, rows


def recorded_profile_command(name: str, time_s: float) -> Command:
    """ログ固有の62.5 Hz指令をゼロ次ホールドで返す。終了後は姿勢を保って停止する。"""
    if not math.isfinite(time_s) or time_s < 0.0:
        raise ValueError("時刻は0以上の有限値にしてください")
    times, rows = _load(name)
    index = min(len(rows) - 1, max(0, bisect_right(times, time_s) - 1))
    target_vx, target_vy, target_yaw, angular_velocity_limit, *_ = rows[index]
    meta = _PROFILE_META[name]
    if time_s >= float(meta["duration_s"]):
        target_vx = target_vy = 0.0
    return Command(
        vx=target_vx, vy=target_vy, frame="world", target_yaw=target_yaw,
        angular_velocity_limit=angular_velocity_limit,
    )


def recorded_profile_samples(name: str) -> list[dict[str, float]]:
    """GUIや評価ツール向けに、正規化済みの指令と元ログ状態を返す。"""
    times, rows = _load(name)
    keys = ("target_vx_world", "target_vy_world", "target_yaw",
            "angular_velocity_limit_rad_s", "logged_pose_x",
            "logged_pose_y", "logged_pose_yaw", "logged_vx_world", "logged_vy_world")
    return [{"time_s": t, **dict(zip(keys, values))} for t, values in zip(times, rows)]


def recorded_profile_initial_motion(name: str) -> tuple[float, float, float]:
    """ログ開始時の並進速度と、先頭区間から推定した角速度を返す。"""
    samples = recorded_profile_samples(name)
    first = samples[0]
    yaw_rates: list[float] = []
    for previous, current in zip(samples[:7], samples[1:8]):
        dt = current["time_s"] - previous["time_s"]
        if dt <= 0.0:
            continue
        yaw_difference = (
            current["logged_pose_yaw"] - previous["logged_pose_yaw"] + math.pi
        ) % (2.0 * math.pi) - math.pi
        yaw_rates.append(yaw_difference / dt)
    omega = float(median(yaw_rates)) if yaw_rates else 0.0
    return first["logged_vx_world"], first["logged_vy_world"], omega


def recorded_profile_source_pose_samples(name: str) -> list[dict[str, float]]:
    """正規化済み軌跡を元rosbagのフィールド座標へ戻して返す。"""
    samples = recorded_profile_samples(name)
    initial = _PROFILE_META[name]["initial_log_pose"]
    initial_x = float(initial["x"])
    initial_y = float(initial["y"])
    initial_yaw = float(initial["yaw"])
    c, s = math.cos(initial_yaw), math.sin(initial_yaw)
    result = []
    for sample in samples:
        x = sample["logged_pose_x"]
        y = sample["logged_pose_y"]
        result.append({
            "time_s": sample["time_s"],
            "logged_source_x": initial_x + c * x - s * y,
            "logged_source_y": initial_y + s * x + c * y,
            "logged_source_yaw": (sample["logged_pose_yaw"] + initial_yaw + math.pi)
                                 % (2.0 * math.pi) - math.pi,
        })
    return result
