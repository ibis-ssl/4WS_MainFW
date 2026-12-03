"""MainのRTT ch1から加速度と角速度を受信し、CSVに保存する。駆動指令は送らない。"""

import argparse
from contextlib import nullcontext, suppress
import csv
from datetime import datetime
import math
from pathlib import Path
import socket
import struct
from threading import Event
import time

from main_rtt.stlink import open_main_rtt


SIGNATURE = b"IMU1"
RECORD = struct.Struct("<4sIII7hH")
FIELDS = ("sequence", "main_ms_est", "imu_errors", "ax_raw", "ay_raw", "az_raw",
          "gx_raw", "gy_raw", "gz_raw", "temp_raw", "gyro_z_calibrated",
          "ax_m_s2", "ay_m_s2", "az_m_s2", "gx_deg_s", "gy_deg_s", "gz_deg_s")


def decode(buffer):
    while len(buffer) >= RECORD.size:
        start = buffer.find(SIGNATURE)
        if start < 0:
            del buffer[:-(len(SIGNATURE) - 1)]
            break
        if start:
            del buffer[:start]
        if len(buffer) < RECORD.size:
            break
        row = RECORD.unpack_from(buffer)[1:]
        del buffer[:RECORD.size]
        accel = tuple(round(value * 9.80665 / 16384, 6) for value in row[3:6])
        gyro = tuple(round(value * 1000 / 32768, 6) for value in row[6:9])
        yield (*row, *accel, *gyro)


def record(link, output, seconds):
    buffer = bytearray()
    writer = csv.writer(output)
    writer.writerow(FIELDS)
    count = missing = error_changes = 0
    previous = first_ms = last_ms = None
    link.settimeout(.05)
    # 前の接続の残りを掃き、継続要求は1秒以内に更新する。
    link.sendall(b"X")
    until = time.monotonic() + .075
    while time.monotonic() < until:
        with suppress(TimeoutError):
            if not link.recv(8192):
                raise ConnectionError("IMU RTTが切断されました")

    next_keep = time.monotonic()
    deadline = next_keep + 3.0
    try:
        while time.monotonic() < deadline:
            now = time.monotonic()
            if now >= next_keep:
                link.sendall(b"S")
                next_keep = now + .25
            try:
                chunk = link.recv(8192)
            except TimeoutError:
                continue
            if not chunk:
                raise ConnectionError("IMU RTTが切断されました")
            buffer.extend(chunk)
            for row in decode(buffer):
                sequence, sampled_ms, errors = row[:3]
                if previous is None:
                    first_ms = sampled_ms
                    deadline = time.monotonic() + seconds
                else:
                    step = (sequence - previous[0]) & 0xffffffff
                    if step == 0 or step > 0x7fffffff:
                        raise RuntimeError("IMUの連番が戻りました。Mainの再起動を確認してください")
                    missing += step - 1
                    error_changes += errors != previous[1]
                writer.writerow(row)
                previous, last_ms = (sequence, errors), sampled_ms
                count += 1
    finally:
        with suppress(OSError):
            link.sendall(b"X")
    if not count:
        raise TimeoutError("IMUサンプルが届きません。Main FWとIMUの状態を確認してください")
    elapsed_ms = (last_ms - first_ms) & 0xffffffff
    hz = (count - 1) * 1000 / elapsed_ms if elapsed_ms else 0.0
    return count, hz, missing, error_changes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=float, default=10.0, help="最初のサンプルからの記録時間（既定10秒）")
    parser.add_argument("--output", type=Path, help="CSV保存先（既定はbuild/hardware以下の時刻付きファイル）")
    parser.add_argument("--serial", help="GUIを使わず記録する場合は、このST-LinkでOpenOCDを起動する")
    args = parser.parse_args()
    if not math.isfinite(args.seconds) or args.seconds <= 0:
        parser.error("--secondsには正の有限値を指定してください")
    output = args.output or Path("build/hardware") / datetime.now().strftime("imu-rtt-%Y%m%d-%H%M%S-%f.csv")
    control = open_main_rtt(args.serial, Event()) if args.serial else nullcontext()
    try:
        with control, socket.create_connection(("127.0.0.1", 19031), timeout=2.0) as link:
            output.parent.mkdir(parents=True, exist_ok=True)
            with output.open("x", encoding="utf-8", newline="") as file:
                print(f"IMU記録中 {output}", flush=True)
                count, rate, missing, errors = record(link, file, args.seconds)
    except (OSError, RuntimeError, ValueError) as error:
        parser.exit(1, f"IMU RTTの記録に失敗しました: {error}\n")
    print(f"{count}点 / {rate:.1f} Hz / 連番欠落 {missing} / IMU異常変化 {errors} / {output}")
    if missing or errors or (args.seconds >= 1.0 and not 490 <= rate <= 510):
        parser.exit(1, "サンプル欠落、IMU異常、または取得レートの低下を検出しました\n")


if __name__ == "__main__":
    main()
