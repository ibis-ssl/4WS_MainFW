"""IMU記録の受信境界、連番欠落、CSV換算を模擬RTTで確認する。"""

import csv
from io import StringIO
import socket
from threading import Thread
import unittest

from main_diagnostics.record_imu_rtt import record
from main_rtt.imu_transport import RECORD, SIGNATURE


class ImuRttTest(unittest.TestCase):
    def test_split_frames_and_sequence_gap(self):
        output = StringIO()
        received = []
        client, remote = socket.socketpair()
        with client, remote:
            remote.settimeout(1.0)

            def imu():
                received.append(remote.recv(1))
                received.append(remote.recv(1))
                first = RECORD.pack(SIGNATURE, 100, 250, 0, 16384, 0, -16384, 0, 0, 0, 0, 1)
                second = RECORD.pack(SIGNATURE, 102, 254, 1, 0, 0, 16384, 0, 0, 0, 0, 0)
                remote.sendall(first[:9])
                remote.sendall(first[9:] + second)
                received.append(remote.recv(1))

            worker = Thread(target=imu)
            worker.start()
            try:
                self.assertEqual(record(client, output, .08), (2, 250.0, 1, 1))
            finally:
                worker.join(1.5)
        self.assertEqual(received, [b"X", b"S", b"X"])
        rows = list(csv.DictReader(StringIO(output.getvalue())))
        self.assertEqual([row["sequence"] for row in rows], ["100", "102"])
        self.assertEqual(float(rows[0]["ax_m_s2"]), 9.80665)
        self.assertEqual(float(rows[0]["az_m_s2"]), -9.80665)
