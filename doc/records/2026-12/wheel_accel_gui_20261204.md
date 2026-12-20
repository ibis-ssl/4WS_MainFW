# 車輪回転数・舵角からの加速度表示

2026-12-04、同じRTT ch2に車輪速度推定を追加し、マウス計測の加速度グラフに機体前後・左右の2本を破線で重ねた。[マウス・車輪計測仕様](../../peripherals.md#rtt-guiでマウス変位速度加速度を表示)

- Debug／Release、`uv run --locked ./Script/test_drivers.py`、GUI・IMU・マウスのホスト試験と `uv run --locked main-rtt-gui --help` が正常終了。実測rpmの換算、舵角無効時の抑止、一定旋回時の加速度項、Tkでマウス2本と車輪破線2本の描画を確認した。
- ST-Link `004500293033510735393935` でMainにReleaseを書き込み、Verify成功。ELF SHA-256は `cabfa6d9e3055b424698448294e77541a41a3ad1cae9df2c55cd9ac930ed5ad8`。起動後は `boot=1 esc=F cal=0`、全輪0 mAだった。
- 停止実機でマウス170点と車輪189点の通知を受信し、操舵未キャリブレーションでは車輪の加速度線を描かないことを確認した。操舵キャリブレーション後の実車輪波形と接地走行時のマウスとの照合は未実施。ログは `build/wheel_odom_*`。

## 専用ウィンドウへの分離

車輪加速度は専用の「車輪計測」とRTT ch3へ分離した。Debug／Releaseビルド、FW・GUI・IMU・マウス・車輪のホスト試験が正常終了した。停止実機にReleaseを書き込み、Verify成功と `boot=1 esc=F cal=0`、全輪0 mAを確認した。

書き込み対象のST-Linkは `004500293033510735393935`。Release ELF SHA-256は `bb37d0ae7561311f9162e8f20f40d47157c7ad9c0bf8ee20c8c5b97ef757669b`。

Tkの実機試験では車輪だけで70点、マウスと並行して車輪累計170点、マウスを止めた後も車輪累計251点まで受信した。マウス側は81点で停止した。走行時の比較は未実施。ログは `build/wheel_separate_*`。
