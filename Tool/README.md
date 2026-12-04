# PCツール

GUI、個別診断、解析の実装を置く。FWのビルド・書き込み・更新や開発検証の実行入口は [Script](../Script/README.md) を参照する。

| 配置 | 内容 |
|---|---|
| `main_rtt/` | RTT GUIとTCP通信・パケット変換 |
| `ui_shared/` | RTT GUIとシミュレーターで共用する速度パッド |
| `diagnostics/` | モーター試験の記録、CAN解析・帯域試算、SWDによる診断値読取り |
| `simulation/` | 4WSのオフラインシミュレーター、試合プロファイルの再生・比較 |
| `openocd/` | ST-Linkを使ったMain RTT接続設定 |

プロジェクトルートのPowerShellで `uv run` を使う。初回はuvが `.venv` を準備する。

| コマンド | 用途 |
|---|---|
| `uv run main-rtt-gui` | ST-Linkが1台ならMainへ自動接続する。DualSenseを自動検出し、接続と入力状態を表示する。[接続・操作](../doc/atlas_bringup.md#rtt-gui) · [DualSenseの操作](../doc/atlas_bringup.md#dualsenseで手動操作) |
| RTT GUIの「IMU計測」 | 機体重心の水平加速度を前後・左右の2軸で表示する。[IMU表示の使い方](../doc/peripherals.md#rtt-guiで水平加速度を表示) |
| RTT GUIの「マウス計測」 | 電源基板のマウスからX/Yの移動量・速度・加速度を表示する。[計測手順](../doc/peripherals.md#rtt-guiでマウス変位速度加速度を表示) |
| RTT GUIの「車輪計測」 | 車輪の回転数・舵角から機体前後・左右の加速度を推定して表示する。[車輪計測手順](../doc/peripherals.md#rtt-guiで車輪ベースの加速度を表示) |
| `uv run --extra can-capture debug-motor-rtt` | RTT、両CAN、ID 0の軸診断を同時に記録。`--steer-repo` にステアFWのローカルパスを指定する。[試験手順](../doc/atlas_bringup.md#rttスクリプト試験) |
| `uv run analyze-atlas-can` | 保存済みのCANRush CSVを解析。引数はCSVのパスと、任意の `--output` |
| `uv run estimate-atlas-can` | CAN帯域の試算。Mainの試験周期を使う場合は `--c610-command-hz 100` |
| `uv run c610-bench --arm` | 車輪を浮かせたG0の正転300 rpmで制御項を比較し、Mainの周期計測値を記録する。[比較試験](../doc/atlas_bringup.md#c610のg0比較試験) |
| `uv run record-imu-rtt --seconds 15` | RTT GUIと同じ接続のch1からIMUの500 HzデータをCSVに記録する。[記録手順](../doc/peripherals.md#rttで走行中のimuを記録) |
| `uv run --extra simulation chassis-sim` | 4WSのGUIシミュレーター。CLIは `--headless` を指定する。[起動・設定](../doc/chassis_simulator.md) |
| `uv run read-monitor` | `app_monitor_status` のSWD読取り。`--serial` 必須、`--elf` で実機に書いたELFを指定 |
| `uv run read-oled-timing` | OLED計測RAMのSWD読取り。`--serial` 必須、`--elf` と `--output` を指定可能 |

`can-capture` は `python-can` と `pyserial` を追加する。RTT GUIはTkを含むPythonを使用する。OpenOCD、Armの `nm`、STM32CubeProgrammerは用途に応じて別途用意する。GUIの実行ファイル探索先はPATHと標準のSTM32CubeCLTインストール先。個別指定は `--programmer` と `--openocd` を使う。

SWD読取りはCPUを一時停止するため、駆動・周期計測の終了後に実行する。`STLINK_SERIAL` を対象のシリアル番号に置き換え、実機への書き込みに使ったELFを指定する。

```powershell
uv run read-monitor --serial STLINK_SERIAL --elf build/Release/4WS_MainFW.elf --output build/hardware/monitor.json
```

従来の記録やログにある `Script/` 配下のパスは取得当時の配置を示す。
