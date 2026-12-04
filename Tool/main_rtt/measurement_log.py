"""計測ワーカーがグラフの間引き前のサンプルをCSVに保存する。"""

from contextlib import contextmanager
import csv
import time


@contextmanager
def measurement_csv(path, fields):
    with path.open("x", encoding="utf-8", newline="") as file:
        writer = csv.writer(file)
        writer.writerow(fields)
        file.flush()
        flush_at = time.monotonic() + .25

        def write(row):
            nonlocal flush_at
            writer.writerow(row)
            now = time.monotonic()
            if now >= flush_at:
                file.flush()
                flush_at = now + .25

        yield write
