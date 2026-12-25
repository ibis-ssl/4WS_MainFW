"""Atlasの初回導入用にブートと確定済みスロットAをまとめる。"""
from pathlib import Path
import struct


def crc32c(data):
    crc = 0xffffffff
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ (0x82f63b78 if crc & 1 else 0)
    return crc ^ 0xffffffff


def check(data, base, capacity):
    sp, pc = struct.unpack_from("<II", data)
    if not (8 <= len(data) <= capacity and 0x20000000 < sp <= 0x20020000
            and sp % 8 == 0 and pc & 1 and base <= pc - 1 < base + len(data)):
        raise ValueError(hex(base))


if __name__ == "__main__":
    out = Path("build")
    boot = (out/"atlas-boot.bin").read_bytes()
    check(boot, 0x08000000, 0x8000)
    for slot, base in enumerate((0x08008000, 0x08040000)):
        data = (out/f"slot{slot}/app.bin").read_bytes()
        check(data, base, 0x38000)
        if data[0x400:0x40c] != b"ATLASJ13BID1" or data[0x410:0x414] != b"AFW1":
            raise ValueError("Atlas Mainのタグ不正")
        if slot == 0:
            build_id = int.from_bytes(data[0x40c:0x410], "little")
        if not build_id or int.from_bytes(data[0x40c:0x410], "little") != build_id:
            raise ValueError("A/BのビルドID不正")
        print(slot, len(data), hex(crc32c(data)))
    a = (out/"slot0/app.bin").read_bytes()
    meta = struct.pack("<4sHH6I", b"OFW1", 1, 36, 1, 4, 0, 0x08008000, len(a), crc32c(a))
    image = (boot.ljust(0x8000,b"\xff") + a).ljust(0x78000,b"\xff")
    (out/"atlas-factory.bin").write_bytes((image + meta + struct.pack("<I",crc32c(meta))).ljust(0x79800,b"\xff"))
