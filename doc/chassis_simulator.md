# 4WS機体シミュレーター

G474_SWCLDvierのオフラインシミュレーター（移植元 `99db83a`）をMainで管理する。既存のGUI、シナリオ、CSV記録、過去ログ再生、SSLプロファイルを引き継いだ。FWとは独立したPCモデルで、実機通信は行わない。

## 起動と記録

MainFWのルートで実行する。GUIにはTk対応のPythonが必要。

```powershell
uv run --locked --extra simulation chassis-sim
uv run --locked --extra simulation chassis-sim --headless --scenario forward --duration 3
uv run --locked --extra simulation chassis-sim --headless --scenario circle_fixed_yaw --duration 4 --detailed
uv run --locked --extra simulation chassis-sim --help
```

ログは `build/simulation/chassis_sim/<実行日時>/` に保存する。`--log-root` で変更できる。`config.json` に設定、`commands.jsonl` に入力と状態変化、`telemetry.csv` に車体・各輪の時系列、`result.json` に完走・制約検査を保存する。通常は10 ms間隔、`--detailed` で物理計算の全ステップを記録する。GUIの「ログを再生」または `--replay <ログディレクトリ>` で既存ログを開ける。移植元のログで未記録のFF・オドメトリ欄は0で補完する。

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

加速度プロットは標準台形3種とSSL実試合5種を実行し、`standard.png`、`ssl.png`、`summary.json` と各試行のログを書き出す。既定の保存先は `build/simulation/profile-acceleration-<日時>/`。計算した床座標加速度を20 ms移動平均し、進行方向とその左向きの成分を表示する。車速0.05 m/s未満では方向別の成分を省く。SSLの速度指令と初期速度は元プロファイルに基づく。グラフの加速度はシミュレーション値。

2026-11-22の移植時は0.5 A・滑りなし設定で直進・反転・その場旋回・通常の円弧・姿勢固定の円弧・SSL方向転換プロファイルの完走、GUI操作とログ再生テストを確認した。
