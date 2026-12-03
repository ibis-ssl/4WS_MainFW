"""MainのRTT ch1のフレームと配信要求をCLI・GUIで共用する。"""

from contextlib import suppress
import struct
import time


IMU_PORT = 19031
SIGNATURE = b"IMU1"
RECORD = struct.Struct("<4sIII7hH")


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


def samples(link, stopped):
    buffer = bytearray()
    link.settimeout(.05)

    def receive():
        try:
            chunk = link.recv(8192)
        except TimeoutError:
            return b""
        if not chunk:
            raise ConnectionError("IMU RTTが切断されました")
        return chunk

    # 前の接続の残りを掃き、継続要求は1秒以内に更新する。
    link.sendall(b"X")
    until = time.monotonic() + .075
    while not stopped() and time.monotonic() < until:
        receive()
    next_keep = last_sample = time.monotonic()
    try:
        while not stopped():
            now = time.monotonic()
            if now - last_sample >= 3.0:
                raise TimeoutError("IMUサンプルが届きません。Main FWとIMUの状態を確認してください")
            if now >= next_keep:
                link.sendall(b"S")
                next_keep = now + .25
            buffer.extend(receive())
            for row in decode(buffer):
                last_sample = now
                yield row
    finally:
        with suppress(OSError):
            link.sendall(b"X")
