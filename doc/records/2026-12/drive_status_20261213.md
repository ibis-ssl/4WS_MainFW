# 2026-12-13 Atlasの駆動状態通知

CAN相手未接続のMainにST-Link（004500293033510735393935）でReleaseを書き込み、リセットした。ELFのSHA-256は `04AE4837FD9D3AD5AC470F6E4D5D0A52C66F8740A7CB3A0E13AA621FA8ECACDA`。

Radxa ZERO経由でPCが共通帰還と[駆動状態通知](../../../specs/common/drive_status.md)を500組受信した。CRC、周期番号、指令エコーが一致し、全件で起動失敗（6）、AI許可なしを確認した。CAN相手が接続された状態での起動、キャリブレーション、手動操作とAI許可の実機試験は行っていない。

ホスト試験 `Script/test_drivers.py` では起動中、J13手動準備完了、手動操作中の判定を確認した。
