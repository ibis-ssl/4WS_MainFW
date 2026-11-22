# 4WSシミュレーターの計算モデルと実装設計

[操作と評価](../chassis_simulator.md)を入口とする。ここでは既定値の根拠、計算順、ログの定義、変更時の検証を示す。

## 設定の根拠

JSONの型と既定値の正本は [Config](../../Tool/simulation/chassis_sim/core.py) にある。時刻・長さ・力にはSI単位を使う。角度は内部でrad、`_deg`付きの設定はdeg、モーター速度はrpm。

| 設定 | 既定値と位置づけ |
|---|---|
| `mass`、`cg_height`、`wheel_radius`、`drive_ratio` | 機体指定の2 kg、0.040 m、0.009 m、3.3:1 |
| `wheel_positions`、`contact_radius` | 固定接地点4点はFL・FR・RL・RRの順。現行座標は[機体諸元](../chassis_simulator.md#mainの既定設定)。`contact_radius=0.067` mは描画スケール。また、旧プリセットで `wheel_positions=null` のときだけ正方形の外接半径に使う |
| `cg_x`、`cg_y`、`yaw_inertia` | 水平重心は機体中心と仮定。ヨー慣性0.0081 kg·m²は半径90 mmの同質量の一様円板近似 |
| `current_limit`、`mu`、`contact_model` | 現行の試験設定は1輪±5 A、床面摩擦係数0.8、摩擦モデル `friction`。仮想的に摩擦円の制約を外す比較は `no_slip` |
| `voltage`、`motor_kt`、`drive_efficiency`、`motor_no_load_rpm_24v`、`wheel_inertia` | 22.2 V、0.005 N·m/A（モーター軸）、1.0、18,000 rpm（24 V時）、3 × 10⁻⁶ kg·m²（車輪軸換算）。性能の見積もりに使う仮定 |
| `steering_counts_per_turn`、`steering_motor_rpm`、`steering_limit_deg`、`steering_tau`、`angle_hysteresis_deg` | 387,286 count/操舵一周、30,000 rpm、±370°、40 ms、5°。旧モデルを引き継いだ操舵近似。実機各輪の応答・可動範囲は要測定 |
| `dt`、`control_period`、`drive_period`、`contact_iterations` | 物理1 ms、参照2 ms、駆動2 ms、接触反復12回。制御2周期は物理刻みの整数倍 |
| `velocity_response`、`acceleration_limit` | 参照速度の応答時定数0.010 s、`no_slip` 時だけ並進加速度上限1.0 m/s²。いずれもモデル設定 |
| `yaw_acceleration_limit`、`yaw_dead_zone_deg`、`yaw_low_accel_zone_deg` | 16π rad/s²、1°、10°。姿勢角モードの参照生成に用いる |
| `drive_controller`、`acceleration_ff`、`wheel_kp`、`wheel_ki` | 既定 `scut`。加速FFは `pi_ff` でのみ使い、既定は同定前の0 A/(m/s²)。`wheel_kp=40`、`wheel_ki=5` は周速度を入力にする `legacy_pi` 専用 |

## 駆動・操舵の換算

C610の帰還速度はローターrpm。本機の3.3:1・半径9 mmでは、車輪周速度 `v = 2πr × rotor_rpm / (60 × 3.3)`。1 m/sあたり約3,501ローターrpm。M2006の純正P36付き製品の公開値は24 Vで無負荷500 rpm、1 N·m時416 rpmであり、いずれも純正出力軸の値。18,000ローターrpmは前者を純正比36で換算したモデル用目安で、ギアヘッド取り外し後の測定値ではない。[DJI M2006製品仕様](https://www.robomaster.com/en-US/products/components/detail/1277)

車輪トルクは `T_wheel = I × motor_kt × drive_ratio × drive_efficiency`。旧モデルは公開トルク定数0.18 N·m/Aを純正出力軸基準と解釈し、36で割って0.005 N·m/Aを置いた。公式性能表の入力電流はESC入力端で測った値なので、表のトルク÷入力電流をCAN指令からの換算には使わない。C610指令は1 countあたり1 mA相当。帰還の実電流rawは換算係数の独立測定が必要。速度モデルの無負荷上限は電圧比例で、同じ向きに加速する電流の上限を回転数に応じて線形に絞る。22.2 Vや連続運転時の熱特性は実機側で別に確認する。[M2006取扱説明書](https://rm-static.djicdn.com/tem/17348/RM%20M2006%20P36%E7%9B%B4%E6%B5%81%E6%97%A0%E5%88%B7%E5%87%8F%E9%80%9F%E7%94%B5%E6%9C%BA%E4%BD%BF%E7%94%A8%E8%AF%B4%E6%98%8E.pdf) · [C610取扱説明書](https://rm-static.djicdn.com/tem/17348/RoboMaster%20C610%20Brushless%20DC%20Motor%20Speed%20Controller%20User%20Guide.pdf)

操舵軸上限は `(steering_motor_rpm / 60) × 2π × 4096 / steering_counts_per_turn`。既定では約33.2 rad/s。これはモーター軸の上限からの換算。実舵角の応答には別に一次遅れと機械端の制約を掛ける。

### M2006の巻線と電流上限

DJIのM2006 P36取扱説明書の電気特性表に、相抵抗461 mΩ、相インダクタンス64.22 µH、極対数7、定格電圧24 V、速度定数32.96 rpm/Vがある。速度定数を純正36:1の出力軸値として換算すると、ローター基準で約1,187 rpm/V。同じ電圧の定義で逆数をSI単位に換算すると約0.00805 V·s/rad。表から巻線結線、線間測定値への換算、逆起電力の相／線間や実効値／ピークの定義は確定できない。[M2006取扱説明書 p.9](https://rm-static.djicdn.com/tem/17348/RM%20M2006%20P36%E7%9B%B4%E6%B5%81%E6%97%A0%E5%88%B7%E5%87%8F%E9%80%9F%E7%94%B5%E6%9C%BA%E4%BD%BF%E7%94%A8%E8%AF%B4%E6%98%8E.pdf#page=9)

C610の±10 AはCANのトルク電流指令範囲で、Mainの7.5 Aはその範囲内で設定した上限。DJIのM2006性能表にある3 AはC610使用時の定格点のESC入力電流、27.3 AはZ650使用時の拘束試験のESC入力電流。巻線やC610のトルク電流と比べる際は電流の定義をそろえる。[M2006取扱説明書 p.8](https://rm-static.djicdn.com/tem/17348/RM%20M2006%20P36%E7%9B%B4%E6%B5%81%E6%97%A0%E5%88%B7%E5%87%8F%E9%80%9F%E7%94%B5%E6%9C%BA%E4%BD%BF%E7%94%A8%E8%AF%B4%E6%98%8E.pdf#page=8) · [C610取扱説明書](https://rm-static.djicdn.com/tem/17348/RoboMaster%20C610%20Brushless%20DC%20Motor%20Speed%20Controller%20User%20Guide.pdf)

Main FWのRTT手動駆動では、C610使用時の24 V・無負荷500 rpm（純正減速機出力軸）から、速度定数と同じ定義で等価電圧を `V_eff = V_bat × 500 / (24 × 32.96)` とする。定格点の416 rpm・1 N·mを使い、同じ定義でトルク電流を `1 / 0.18 = 5.56 A`、速度差に対応する電圧を `(500 − 416) / 32.96 = 2.55 V` と見積もる。両者から求めた等価抵抗は0.459 Ωで、公称相抵抗0.461 Ωとの差は約0.5%。この整合を根拠に、0.461 Ωを駆動側の準定常モデルに採用した。[M2006取扱説明書 pp.8–9](https://rm-static.djicdn.com/tem/17348/RM%20M2006%20P36%E7%9B%B4%E6%B5%81%E6%97%A0%E5%88%B7%E5%87%8F%E9%80%9F%E7%94%B5%E6%9C%BA%E4%BD%BF%E7%94%A8%E8%AF%B4%E6%98%8E.pdf#page=8)

各輪の駆動可能電流は `I_available = min(7.5, max(0, (V_eff − |rpm_rotor| / 1186.56) / 0.461))` A。22.2 Vの場合、ローター約12,547 rpm（直進約3.58 m/s）までは電圧側の見積もりで7.5 Aに達し、約16,650 rpmで0 Aになる。Main FWは駆動側の力換算に暫定のトルク伝達率0.8と接地力伝達率0.8を掛け、`1.833 × 0.8 × 0.8 ≈ 1.173 N/A` を駆動力の可否判定とFF換算に使う。重心高30 mmで直進加速度5 m/s²を要求すると後輪は約2.65 Aを要するため、22.2 Vで参照加速度が下がり始めるのは約4.34 m/s。計算には実機の減速比3.3と車輪半径9 mmを使う。制動時は従来の7.5 Aを使用する。巻線温度による抵抗変化、インダクタンスによる過渡応答、回生時の制約は含めていない。シミュレーターは従来の無負荷回転数に基づく線形モデルを使用する。

## シミュレーションの計算順

1. **車体参照を生成する。** 並進・ヨーの要求加速度を、外部指令と直前の内部参照の差から作る。並進は座標変換時に回転座標の項 `ω × v` を扱うため、速さが一定でも進行方向が曲がれば横加速度が生じる。姿勢角指令では最短の角度差から停止可能速度 `sqrt(2 × yaw_acceleration_limit × |角度差|)` を作り、1°の死帯、10°未満の立ち上がり加速度半減、指令された角速度上限を適用する。
2. **要求の実現可能性を調べる。** `friction` では要求する並進・角加速度に共通の倍率を掛ける。候補倍率で輪荷重を求め、必要な合力・ヨーモーメントを満たす荷重重み付き最小二乗の力配分で、摩擦円と舵方向のモーター能力を検査する。倍率が1で成立しない場合は固定16回の二分探索を使う。評価時の舵角は要求速度から選んだ目標角。この倍率は採用した力配分の範囲での結果で、操舵経路を含む最大加速度の大域最適化とは異なる。
3. **各輪の目標を求める。** 重心から各接地点までのベクトルを `(x,y)` として、速度ベクトルを `(vx−ωy, vy+ωx)` とする。上限超過時は全輪を共通倍率で縮小。零速なら前回の舵角を保持する。可動範囲内の等価角と180°反転＋駆動反転から連続角を選び、ヒステリシスを掛ける。実舵角が遅れている間は、舵角誤差のcosで駆動目標を補償する。
4. **電流とトルクを更新する。** `scut` は丸めたローターrpmから比例・条件付き積分・測定値微分を計算し、最終電流をmA刻みにする。2 msでのDフィルタの旧値重みは0.09。`pi_ff` は旧PIに固定0.13 A＋速度比例0.0000273 A/rpmの損失FFを加え、任意に目標周速差分の加速FFも加える。参照の制限・操舵の補償・接地を含む仮想車体用の方式で、Mainの実機試験とは入力条件が異なる。
5. **接触反力と状態を更新する。** 現時点の床座標加速度は前回ステップの運動から求める。平坦路の準静的荷重の釣り合いは `ΣN=mg`、`ΣxN=mg·cg_x−mh·ax_body`、`ΣyN=mg·cg_y−mh·ay_body`。四点支持は合力とモーメントだけでは一意にならないため、非負の最小ノルム解を使う。支持が成立しない場合は `model_invalid`。
6. **力を車体と車輪へ戻す。** 接地点の縦・横相対速度に対してインパルスを反復計算し、`friction` では `hypot(J_long, J_lat) ≤ μN·dt` に射影する。接触によって運動エネルギーが増える更新は縮小する。半陰的Euler法で車体の位置・姿勢を積分する。`no_slip` では摩擦円による切り詰めを省くため、反復残差や舵角不整合は別に観察する。
7. **車輪オドメトリを独立に積分する。** 実舵角と符号付き周速を平面速度ベクトルに戻し、固定幾何から作った擬似逆行列で機体中心の速度を復元する。この速度をオドメトリの姿勢で床座標に変換し、位置と姿勢を積分する。重心をオフセットした設定では、物理モデルの位置・速度は重心基準、オドメトリは機体中心基準になる。

## 出力の読み方

- CSVの `vx/vy/ax/ay/x/y/yaw` は物理モデルの床座標成分、`body_vx/body_vy` は機体座標。入力を `command_*`、制限後の参照を `target_*`、車輪オドメトリを `odom_*` に記録する。`limits` はその時点の制限理由。
- 各輪の接地力は車輪座標で、`force_long` は前向き正、`force_lat` は左向き正。`drive_force` は車輪軸トルク÷半径で、車輪の回転加速にも使われる。摩擦円を評価する際は `force_long` と `force_lat` を使う。 `normal_force` はN、`slip_long/slip_lat` は相対速度m/s、`friction_usage` は合力÷μN。
- GUIの車輪の力はトルク換算力が実線、接地縦力が点線、接地横力が破線。車体の加速度は、速度ベクトルに射影した進行方向・横方向と中心の矢印を表示する。定速円弧での横加速度の基準は `v²/R`。車体の向きを固定する円弧ではヨーレートを0付近に保つ。
- この近似はタイヤ特性・ロール過渡・熱保護・電源降下・CAN遅延・実機センサー誤差を再現しない。摩擦係数とトルク換算を含めた実機との照合には接地状態での測定が必要。旧1軸の実機ブリッジは別設計で、現在のGUIやCLIにハードウェア接続機能はない。

## 改修箇所と再確認

| 責務 | 実装 |
|---|---|
| 機体設定、前後運動学、制御、剛体・接触・状態 | [core.py](../../Tool/simulation/chassis_sim/core.py) の `Config`、`Command`、`Simulator.reset/step/snapshot`、`inverse_kinematics`、`select_angle` |
| シナリオと固定プロファイル | [scenarios.py](../../Tool/simulation/chassis_sim/scenarios.py)、[profiles.py](../../Tool/simulation/chassis_sim/profiles.py)、[recorded_profiles.py](../../Tool/simulation/chassis_sim/recorded_profiles.py) |
| CLI、ログ、GUI | [cli.py](../../Tool/simulation/chassis_sim/cli.py)、[recording.py](../../Tool/simulation/chassis_sim/recording.py)、[gui.py](../../Tool/simulation/chassis_sim/gui.py)、[rendering.py](../../Tool/simulation/chassis_sim/rendering.py)、[共通の速度パッド](../../Tool/ui_shared/velocity_pad.py) |

計算は壁時計を使わない固定刻み。GUIはイベントごとの処理時間を制限し、遅延時は未処理時間を持ち越す。描画用の間引きは記録周期と独立している。コア変更後は、座標・力とモーメントの釣り合い、正負と操舵端、電流・摩擦制約、接触の散逸、刻み半減時の収束、再現性をテストし、CLIとGUIの両方で同じモデルを実行する。[検証コマンド](../chassis_simulator.md#sslプロファイルと検証)

摩擦力配分の検討では、国内の独立ステア運動学・角度最適化の実装と、実車の車輪力配分を参照した。有限の操舵端、横力と縦力の共通制約、固定半径を保ちながら加速できるかは、今後のモデル改修でも維持する評価項目。[NITICの運動学](https://github.com/NITIC-Robot-Club/nhk2025b_ros2/blob/main/src/control/nhk2025b_swerve_calculator/src/swerve_calculator.cpp) · [UdonLibraryの操舵最適化](https://github.com/udonrobo/UdonLibrary/blob/main/src/Udon/Algorithm/SteerOptimizer.hpp) · [Park・Gerdesのタイヤ力配分](https://ddl.stanford.edu/publications/conference-proceeding/optimal-tire-force-allocation-trajectory-tracking-over-actuated)
