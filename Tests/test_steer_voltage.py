"""ステアの温度・電圧を旧形式と混在させたときのPC側の表示値を検証する。"""
import unittest
from unittest.mock import Mock

from Script.main_debug_rtt import read_temperature
from Tool.diagnostics.analyze_atlas_can import FRAMES, decode_last


class SteerVoltageTests(unittest.TestCase):
    def test_rtt(self):
        rtt = Mock()
        base = "TEMP seen=F valid=B decic=250,-15,-32768,0"
        rtt.call.return_value = base + " mv=23456,65535"
        sample = read_temperature(rtt)
        self.assertEqual(sample["celsius"], [25, -1.5, None, 0])
        self.assertEqual(sample["steer_voltage_v"], [23.456, None])
        rtt.call.return_value = base
        self.assertEqual(read_temperature(rtt)["steer_voltage_v"], [None, None])

    def test_can(self):
        for identifier in (0x290, 0x292):
            self.assertEqual(FRAMES[identifier][0], 6)
            payload = bytes.fromhex("FD 00 CE FF A0 5B")
            self.assertEqual(decode_last(identifier, payload),
                             dict(celsius=[25.3, -5], battery_v=23.456))
            for tail in (b"", bytes([255, 255])):
                self.assertIsNone(decode_last(identifier, payload[:4] + tail)["battery_v"])
