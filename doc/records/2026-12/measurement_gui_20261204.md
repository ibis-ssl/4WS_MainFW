# RTT GUIの計測統合とCSV保存

2026-12-04、IMU・マウス・車輪を1つの計測ウィンドウに統合した。各系統を独立して有効化でき、表示用データと受信値を、描画用の間引き前に系統別のCSVへ保存する。[操作とログ](../../peripherals.md#rtt-guiの計測とログ)

- `uv run --locked main-rtt-gui --help`、`uv run --locked record-imu-rtt --help`、RTT GUI・IMU・マウス・車輪のホスト試験は成功。
- 停止実機で3系統を同時に起動し、マウスだけを停止後に再開した。IMUと車輪の受信を継続し、`imu.csv` 1,159行、`wheel.csv` 233行、`mouse.csv` 89行、`mouse-02.csv` 60行を保存した。停止時に全ワーカーが終了し、Mainの全輪0 mAを確認した。
- ログは `build/hardware/measurement-20261204-231943-jp71kclb/`、画面操作試験の出力は `build/gui_measurement_20261204.log`。走行中のログは未取得。
