# 4WS機体シミュレーター

G474_SWCLDvierのオフラインシミュレーター（移植元 `99db83a`）をMainで管理する。FWとは独立したPCモデルで、実機通信は行わない。操作・設定・評価は本書、計算式・設定値の出典・改修箇所は[計算モデルと実装設計](design/chassis_simulator_model.md)、旧モデルとMainの測定結果は[検証記録](records/2026-11/chassis_sim_migration.md)を参照する。

## 起動と記録

MainFWのルートで実行する。GUIにはTk対応のPythonが必要。

```powershell
uv run --locked --extra simulation chassis-sim
uv run --locked --extra simulation chassis-sim --headless --scenario forward --duration 3
uv run --locked --extra simulation chassis-sim --headless --scenario circle_fixed_yaw --duration 4 --detailed
uv run --locked --extra simulation chassis-sim --help
```

ログは `build/simulation/chassis_sim/<実行日時>/` に保存する。`--log-root` で変更できる。`config.json` に設定、`commands.jsonl` に入力と状態変化、`telemetry.csv` に車体・各輪の時系列、`result.json` に完走・制約検査を保存する。通常は10 ms間隔、`--detailed` で物理計算の全ステップを記録する。GUIの「ログを再生」またはGUI起動時の `--replay <ログディレクトリ>` で既存ログを開ける。移植元のログで未記録のFF・オドメトリ欄は0で補完する。

CLIはGUIと同じコアで、実時間の待ちを入れずに実行する。指定した秒数は物理刻みの整数ステップへ切り上げる。終了コードは、完走かつ制約検査合格なら0、モデル範囲外・中断・制約違反なら1、引数・設定・ファイルのエラーなら2。`constraints_passed` は電流・操舵・摩擦などの検査で、追従誤差は別に確認する。ログの時刻はシミュレーション時刻。

### GUI操作

同じ速度パッドと座標・旋回の指令を実機で使う場合はRTT GUIを起動する。[実機の手動操作](atlas_bringup.md#rttで機体を手動操作)

| 操作 | 動作 |
|---|---|
| 開始／一時停止／1ステップ | 計算を開始、時刻を停止、または物理刻み1回分だけ進める。既定の1ステップは1 ms |
| 停止指令／リセット | 停止指令は並進・角速度を0にして姿勢角制御を解除する。リセットは状態を時刻0へ戻す |
| 速度指令と座標系 | 並進速度はm/s。`body` は機体の前・左、`world` は床座標。旋回は角速度rad/s、または世界座標での絶対姿勢degを指定。反時計回りが正。姿勢角モードの上限は10 rad/s |
| マウスパッド | 手動時に左クリック・ドラッグで入力。上が+x、左が+y。離すと保持し、右クリックで並進のみ0にする。外周速度は操作範囲で、機体の速度制限は別に適用する |
| 物理設定・設定保存／読込 | 停止中に編集し、適用するとリセットする。保存したJSONはCLIでも読める |
| 記録開始／記録終了 | 時系列を保存し、記録終了またはウィンドウを閉じると結果を確定する |
| ログを再生／再生を終了 | 再生中は保存状態を表示。終了するとログの設定で時刻0の計算へ戻る |

機体図では目標舵角と実舵角、トルク換算駆動力、接地横力、車体加速度を確認できる。数値・ログの舵角は連続角、車輪の向きは一周に折り返して描画する。世界座標図は通常3 m四方で、機体が表示中心から1.08 m以上離れると視野を追従させる。SSLでは実試合の軌跡も破線で重ね、必要に応じて視野を広げる。時系列表示は直近10秒、表示用履歴は約1,000点、画面の軌跡は最大6,000点。保存ログは表示履歴と独立している。

### シナリオ

| 名前 | 確認内容 |
|---|---|
| `idle`、`forward`、`lateral`、`diagonal` | 停止保持、前進、左移動、斜め移動 |
| `spin`、`circle`、`circle_fixed_yaw` | その場旋回、機体の向きも回る円弧、姿勢固定で進行方向だけを回す円弧 |
| `heading_step`、`heading_moving`、`heading_wrap` | 0→90→−90°、世界座標で移動しながら姿勢変更、±180°をまたぐ姿勢変更 |
| `direction_change`、`reversal`、`combined` | 急な方向変更、前進から後退、並進と旋回 |
| `steering_boundary`、`acceleration` | 移動方向を連続回転させて操舵端を確認、速度上限を超える要求と反転 |
| `profile_forward`、`profile_diagonal`、`profile_lateral` | 台形速度入力の追従評価 |
| `ssl_*` | 下記のSSL実試合指令を再生 |

## Mainの既定設定

車体中心基準の座標は、前が+x、左が+y。接地点は操舵しても固定とし、中立舵角・正回転で前進する。GUI・CSVの輪名は旧ログとの対応を保つ。

| 輪名 | Mainの対応 | 接地点 x, y [mm] |
|---|---|---|
| FL | G3、ステアID 1 M1、C610 ID 4 | +42, +52 |
| FR | G0、ステアID 0 M0、C610 ID 1 | +42, −52 |
| RL | G2、ステアID 1 M0、C610 ID 3 | −50, +44 |
| RR | G1、ステアID 0 M1、C610 ID 2 | −50, −44 |

- 質量2 kg、重心高40 mm、車輪径18 mm。減速はギアヘッドを外したM2006から車輪まで3.3:1。
- 上位参照と駆動制御は2 ms、接地計算は1 ms。駆動電流は次の制御周期まで保持する。初期の `scut` はKp 0.030 A/rpm、Ki 0.00030 A/(rpm·s)、Kd 0.00005 A·s/rpm、死帯5 rpm、条件付き積分、測定値微分の旧値重み0.09。シミュレーターの電流上限は各輪の連続定格として±5 A。実機の初回試験では±0.5 Aを使用した。[実機の駆動条件](records/2026-11/c610_scut_20261122.md)
- `contact_model=no_slip` は接地反力を求めるときの摩擦円制限を省略した近似。操舵が揃わない場合や反復計算による相対速度の残差は記録する。並進加速度の参照上限1.0 m/s²は比較用の仮定。横加速度は床座標上の速度変化から求める。輪荷重は表示用に計算し、摩擦上限には使わない。
- 既定の `contact_model=friction` は荷重移動・摩擦円・加速度探索を有効にする。床面の摩擦係数は0.8。重心の水平位置、ヨー慣性、トルク定数、回転慣性、電圧・速度特性、操舵応答と許容角はモデル仮定。実機の操舵電流制限とマウス・IMUの誤差はこのモデルに含めていない。
- 実舵角・車輪周速から車体速度を最小二乗で求め、姿勢と位置を積分する。CSVの `odom_*` はこの車輪オドメトリで、`x/y/yaw` と `vx/vy/omega` は物理モデルの状態。

GUIの物理設定、または `--config <設定JSON>` で条件を変える。 `drive_controller=pi_ff` は旧PIと損失FFを使う比較条件で、`acceleration_ff`（A/(m/s²)）で加速FFを加える。加速FFは実機同定前のため既定0。車体の参照生成、操舵時の周速補償と接地モデルを含むため、シミュレーションは単輪のRTT試験そのものの再生ではない。移植前の物理・制御設定に戻す場合は `--preset steer-reference` を使う。

たとえば `{"drive_controller":"pi_ff","contact_model":"no_slip"}` をUTF-8のJSONに保存し、`--config` で指定すると、記載した項目だけMainの既定値から変更できる。旧プリセットの初期値をもとに変更したい場合は、そのプリセットで記録した `config.json` を編集する。

## SSLプロファイルと検証

```powershell
uv run --locked --extra simulation chassis-sim --headless --scenario ssl_direction_change_robot2 --duration 8
uv run --locked --extra simulation python Tool/simulation/compare_ssl_profiles.py --help
uv run --locked --extra simulation python Tool/simulation/plot_profile_acceleration.py
uv run --locked --extra simulation python Tool/simulation/evaluate_chassis_speed.py --help
uv run --locked --extra rosbag-profile python Tool/simulation/extract_ssl_profiles.py --help
uv run --locked --extra simulation python -m unittest discover -s Tests -p 'test_chassis*.py'
uv run --locked --extra simulation python -m unittest discover -s Tests -p test_ssl_profiles.py
```

加速度プロットは標準台形3種とSSL実試合5種を実行し、`standard.png`、`ssl.png`、`summary.json` と各試行のログを書き出す。既定の保存先は `build/simulation/profile-acceleration-<日時>/` で、`--output` で変更できる。計算した床座標加速度を20 ms移動平均し、進行方向とその左向きの成分を表示する。車速0.05 m/s未満では方向別の成分を省く。SSLの速度指令と初期速度は元プロファイルに基づく。グラフの加速度はシミュレーション値。

### 固定速度の追従評価

前後・斜め・左右の3方向とも、0.5秒まで静止し、1.25秒で+3 m/s、2.25秒まで定速、3秒で停止。3.5秒から再び加速し、4秒で−2 m/s、4.75秒まで定速、5.25秒で停止し、6秒まで記録する。斜めは各軸に速度の1/√2を与える。

```powershell
uv run --locked --extra simulation python Tool/simulation/evaluate_chassis_speed.py
```

出力は `build/simulation/speed_tracking/<実行日時>/` の `summary.json`、`tracking.png`、各方向の詳細ログと `tracking.json`。`--output-root` で保存先、`--config` で設定、`--baseline <過去のsummary.json>` で比較元を指定できる。重ね描きには過去の集計に記載されたログも必要。評価は外部速度プロファイルと車体速度の差を使う。合格基準は速度ベクトル誤差のRMS 0.10 m/s以下、最大0.25 m/s以下、定速時のオーバーシュート0.06 m/s以下、定速後半の誤差と停止後の残留速度は各0.03 m/s以下。3方向すべてで追従と制約を満たした場合は終了コード0、いずれかが不合格なら1。

### SSL実試合ログの比較と再生成

同梱の6秒区間は `ssl_inplay_robot8`、`ssl_heading_robot5`、`ssl_direction_change_robot2`、`ssl_high_speed_robot4`、`ssl_endgame_robot3`。[/robot_commands の由来情報](../Tool/simulation/chassis_sim/profile_data/manifest.json)に、ロボットID・元ログの区間・初期姿勢・サンプル周期を保存している。入力は床座標速度、絶対yaw目標、yaw速度の上限。初期の位置と姿勢を原点に正規化し、約62.5 Hzの入力を次のサンプルまで保持する。yaw速度上限が0のサンプルでは、姿勢誤差から求めた角速度指令を0に制限する。由来情報の並進加速度3 m/s²は旧Orionの参考値で、現在の再生ではMainの設定と制約を使う。

GUIや通常の `chassis-sim --headless` は静止から実行する。試合途中の運動を元ログと比較するときは下記の専用ツールを使う。先頭の並進速度と初期約0.1秒の姿勢差分から推定した角速度で、車体と車輪を初期化してから実行する。元ログ側の姿勢値は試合ワールドモデルの推定値。CSVの `logged_source_*` には正規化前の値も記録される。

```powershell
uv run --locked --extra simulation python Tool/simulation/compare_ssl_profiles.py --profile ssl_direction_change_robot2
```

`--profile` は複数回指定でき、省略すると全5件。出力は `build/simulation/ssl_comparison/<実行日時>/` の時刻別CSV、`trajectory_comparison.png`、`summary.json`。`--config` と `--output-root` で変更できる。加速度プロットもこの初期運動を使う。

CSVの再生成には元の圧縮MCAP `rosbag_vstraps/log.mcap.zstd` と、同じROS bagの `metadata.yaml` が必要。元の抽出対象は `/robot_commands` の `crane_msgs/msg/RobotCommands`。フィールド再生や通常の比較は同梱CSVだけで実行できる。下記のパスを手元のファイルに置き換える。

```powershell
uv run --locked --extra rosbag-profile python Tool/simulation/extract_ssl_profiles.py `
  --source "<log.mcap.zstd>" --metadata "<metadata.yaml>" --output build/simulation/extracted-profiles
```
