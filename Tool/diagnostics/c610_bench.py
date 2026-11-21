"""G0のC610制御比較をRTTで実行し、Mainの10 ms計測値をCSVに保存する。"""

import argparse
import csv
from datetime import datetime
import json
from pathlib import Path
import select
import statistics
import threading
import time

from main_rtt.stlink import list_probes, open_main_rtt


PROFILES = ("baseline", "no_i", "no_ff", "p_only", "p_double", "p_fast_ramp", "no_fixed_ff", "p_limit_025", "scut")
FIELDS = ("ms", "drive", "target_rpm", "rpm", "filtered_rpm", "raw_current", "p_ma", "i_ma", "ff_ma", "cmd_ma",
          "g1_rpm", "g2_rpm", "g3_rpm", "d_ma")
IDLE = ("1", "1", "2", "F", "0,0,0,0")


class CommandRejected(RuntimeError):
    pass


class RttLog:
    def __init__(self, link, output):
        self.link = link
        self.output = output
        self.incoming = bytearray()
        self.start = time.monotonic()

    def record(self, direction, line):
        entry = {"t": round(time.monotonic() - self.start, 6), direction: line}
        self.output.write(json.dumps(entry) + "\n")

    def send(self, command):
        self.record("tx", command)
        self.link.sendall((command + "\n").encode("ascii"))

    def read(self, timeout=.04):
        if b"\n" not in self.incoming:
            if not select.select([self.link], [], [], timeout)[0]:
                return None
            data = self.link.recv(4096)
            if not data:
                raise ConnectionError("RTTが切断されました")
            self.incoming.extend(data)
        if b"\n" not in self.incoming:
            return None
        end = self.incoming.index(10)
        value = bytes(self.incoming[:end]).decode("ascii").strip()
        del self.incoming[:end + 1]
        self.record("rx", value)
        return value

    def expect(self, prefix):
        deadline = time.monotonic() + 1
        while time.monotonic() < deadline:
            line = self.read()
            if line and line.startswith(prefix):
                return line
            if line and line.startswith("REJECT "):
                raise CommandRejected(line)
        raise TimeoutError(f"{prefix} の応答がありません")

    def status(self):
        self.send("status")
        return dict(part.split("=", 1) for part in self.expect("MAIN ").split()[1:])


def capture(rtt, profile, path):
    rows = []
    stop = None
    tx_timing = None
    for attempt in range(3):
        initial = rtt.status()
        if tuple(initial[key] for key in ("boot", "mode", "state", "esc", "ma")) != IDLE:
            raise RuntimeError(f"Mainが試験開始状態ではありません: {initial}")
        rtt.send(f"bench {profile}")
        try:
            rtt.expect("OK bench")
            break
        except CommandRejected:
            # 帰還が静止条件へ戻るまで待つ。受理済み・中断済みの駆動は自動で繰り返さない。
            if attempt == 2:
                raise
            time.sleep(.4)
    with path.open("w", newline="", encoding="utf-8") as file:
        writer = csv.DictWriter(file, fieldnames=FIELDS)
        writer.writeheader()
        deadline = time.monotonic() + 5
        next_keep = 0
        while time.monotonic() < deadline:
            now = time.monotonic()
            if now >= next_keep:
                rtt.send("keep")
                next_keep = now + .10
            line = rtt.read()
            if line and line.startswith("BENCH STOP "):
                stop = line[11:]
                continue
            if line and line.startswith("BENCH WATCH "):
                continue
            if line and line.startswith("BENCH TX "):
                keys = ("submitted_pairs", "skipped_cycles", "min_submit_gap_ms", "max_submit_gap_ms")
                tx_timing = dict(zip(keys, map(int, line.split()[2:]), strict=True))
                continue
            if line == "BENCH END":
                return rows, stop, tx_timing
            if line and line.startswith("BENCH "):
                values = list(map(int, line[6:].split(",")))
                if len(values) == len(FIELDS) - 1:
                    values.append(0)
                row = dict(zip(FIELDS, values, strict=True))
                writer.writerow(row)
                rows.append(row)
    raise TimeoutError("測定の終了応答がありません")


def summarize(rows):
    drive = [r for r in rows if r["drive"]]
    coast = [r for r in rows if not r["drive"]]
    if not drive or not coast or coast[0]["ms"] < 2180:
        raise RuntimeError("試験が途中で停止しました。CSVと最終状態を確認してください")
    last = drive[-1]["ms"]
    steady = [r["rpm"] for r in drive if r["ms"] >= last - 500]
    settled_at = None
    in_band_at = None
    previous = drive[0]["ms"]
    for row in drive:
        now = row["ms"]
        if now - previous > 15 or abs(row["rpm"] - 300) > 15:
            in_band_at = None
        if abs(row["rpm"] - 300) <= 15:
            if in_band_at is None:
                in_band_at = now
            if now - in_band_at >= 100:
                settled_at = in_band_at
                break
        previous = now
    return {
        "samples": len(rows), "max_gap_ms": max(b["ms"] - a["ms"] for a, b in zip(rows, rows[1:])),
        "start_ms": next((r["ms"] for i, r in enumerate(drive[:-2]) if all(s["rpm"] >= 40 for s in drive[i:i+3])), None),
        "rise_90_ms": next((r["ms"] for r in drive if r["rpm"] >= 270), None),
        "settle_5pct_100ms": settled_at,
        "peak_rpm": max(r["rpm"] for r in drive), "steady_mean_rpm": round(statistics.mean(steady), 1),
        "steady_min_rpm": min(steady), "steady_max_rpm": max(steady),
        "peak_cmd_ma": max(abs(r["cmd_ma"]) for r in drive),
        "coast_to_10_ms": next((r["ms"] - coast[0]["ms"] for i, r in enumerate(coast)
                                if all(abs(s["rpm"]) <= 10 for s in coast[i:])), None),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", help="複数のST-Linkが接続されている場合のMainのシリアル番号")
    parser.add_argument("--output", type=Path, default=Path("build/hardware") / datetime.now().strftime("c610-bench-%Y%m%d-%H%M%S"))
    parser.add_argument("--repeats", type=int, choices=range(1, 6), default=3)
    parser.add_argument("--profiles", nargs="+", choices=PROFILES, default=PROFILES, help="取得する比較条件。省略時は全条件")
    parser.add_argument("--arm", action="store_true", help="G0を含む全車輪が浮き、安全に駆動できることを確認して実行")
    args = parser.parse_args()
    if not args.arm:
        parser.error("実機駆動には --arm が必要です")
    candidates = [p for p in list_probes() if not args.serial or p.serial == args.serial.upper()]
    if len(candidates) != 1:
        parser.error("MainのST-Linkを --serial で1台に指定してください")
    args.output.mkdir(parents=True)
    selected = [PROFILES.index(name) for name in dict.fromkeys(args.profiles)]
    summary = []
    with open_main_rtt(candidates[0].serial, threading.Event()) as link, (args.output / "rtt.jsonl").open("w", encoding="utf-8", buffering=1) as output:
        rtt = RttLog(link, output)
        try:
            for repeat in range(1, args.repeats + 1):
                profiles = selected if repeat % 2 else reversed(selected)
                for profile in profiles:
                    name = PROFILES[profile]
                    rows, stop, tx_timing = capture(rtt, profile, args.output / f"{repeat}-{name}.csv")
                    if stop != "complete 0 0":
                        raise RuntimeError(f"正常終了を確認できませんでした: {stop}")
                    result = {"repeat": repeat, "profile": name, **summarize(rows), "tx_timing": tx_timing, "final": rtt.status()}
                    summary.append(result)
                    (args.output / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
                    print(name, repeat, result["rise_90_ms"], result["peak_rpm"], flush=True)
                    if result["final"]["state"] != "2" or result["final"]["ma"] != "0,0,0,0":
                        raise RuntimeError("停止条件を確認できませんでした")
                    time.sleep(.25)
        finally:
            rtt.send("stop")
            rtt.expect("OK stop")
            time.sleep(.2)
            print("Final:", rtt.status(), flush=True)
    print(args.output.resolve())
