"""MainのRTT ch1のフレームと配信要求をCLI・GUIで共用する。"""

from contextlib import suppress
import struct
import time


IMU_PORT = 19031
SIGNATURE = b"IMU1"
RECORD = struct.Struct("<4sIII7hH")
IMU_FIELDS = ("sequence", "main_ms_est", "imu_errors", "ax_raw", "ay_raw", "az_raw",
              "gx_raw", "gy_raw", "gz_raw", "temp_raw", "gyro_z_calibrated",
              "ax_m_s2", "ay_m_s2", "az_m_s2", "gx_deg_s", "gy_deg_s", "gz_deg_s")


def frames(buffer, layout, signature):
    while len(buffer) >= layout.size:
        start = buffer.find(signature)
        if start < 0:
            del buffer[:-(len(signature) - 1)]
            break
        if start:
            del buffer[:start]
        if len(buffer) < layout.size:
            break
        row = layout.unpack_from(buffer)[1:]
        del buffer[:layout.size]
        yield row


def decode(buffer):
    for row in frames(buffer, RECORD, SIGNATURE):
        accel = tuple(round(value * 9.80665 / 16384, 6) for value in row[3:6])
        gyro = tuple(round(value * 1000 / 32768, 6) for value in row[6:9])
        yield (*row, *accel, *gyro)


def samples(link, stopped, decoder=decode, *, sensor="IMU"):
    buffer = bytearray()
    link.settimeout(.05)

    def receive():
        try:
            chunk = link.recv(8192)
        except TimeoutError:
            return b""
        if not chunk:
            raise ConnectionError(f"{sensor} RTTが切断されました")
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
                raise TimeoutError(f"{sensor}サンプルが届きません。Main FWとセンサーの状態を確認してください")
            if now >= next_keep:
                link.sendall(b"S")
                next_keep = now + .25
            buffer.extend(receive())
            for row in decoder(buffer):
                last_sample = now
                yield row
    finally:
        with suppress(OSError):
            link.sendall(b"X")
