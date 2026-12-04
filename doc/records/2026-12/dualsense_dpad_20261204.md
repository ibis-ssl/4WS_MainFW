# DualSense十字キーの単方向入力

2026-12-04、RTT GUIの手動操作に十字キーを追加した。R1で許可した状態では1方向の入力を優先し、複数方向の同時押しでは速度指令をゼロにする。[DualSenseの操作](../../atlas_bringup.md#dualsenseで手動操作)

`uv run --locked python -m unittest discover -s Tests -p test_main_rtt_gui.py` で13件成功。4方向の符号、スティックとの同時入力、複数方向押し、L1、R1の中立判定とGUIからのRTTパケットを確認した。USB実機は `uv run --locked python -m main_rtt.dualsense --seconds 1` で49回認識し、十字キー各方向の中立を確認した。実ボタン押下と接地駆動は未実施。
