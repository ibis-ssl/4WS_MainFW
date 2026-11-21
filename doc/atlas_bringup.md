# Atlas／C610 結合開発

MainFWで2系統のCANを使う開発の入口。ステア基板・C610のPC単体検証と、MainFWでの実装・結合確認を区別する。

## 現在地

| 項目 | PCをMainの代役にした確認 | Main側 |
|---|---|---|
| ステア2基板 | 基板IDの識別、初期化・操舵指令・SPI角帰還 | Mainに角度指令・校正・帰還の処理を実装。実機結合は未検証 |
| C610×4 | 2バスの帰還・グループ指令、PC速度PI・0 A停止 | Mainの300ローターrpm正転と0 A惰行停止を車輪浮上状態で計測。高速域・逆転・能動減速は未確認。[300 rpmの評価](records/2026-11/c610_baseline_20261121.md) |
| 周期と遅延 | PC＋USB-CANで帰還がC610各約1 kHz、ステア約480 Hzを計測 | 角度500 Hz・基板状態10 Hzを目標に実装。C610の500 Hz指令はG0駆動時に両バスで計測済み |

直近のPC駆動記録ではg0/g2/g3の回転を確認し、g1（基板0 M1、C610 ID 2）は電流帰還が変化してもほぼ0 rpsだった。2026-11-20にユーザーから動作確認としてOKとの報告があった。Main結合でも各輪の追従を確認する。

ステア側の参照版は `4WS_G474_Controller` の `1100950374bee9db758e3361872e91e9140504e7`。同じ作業環境のチェックアウト名は `G474_SWCLDvier`。[ステアFW仕様](https://github.com/ibis-ssl/4WS_G474_Controller/blob/1100950374bee9db758e3361872e91e9140504e7/doc/fw_spec.md) · [PC速度試験](https://github.com/ibis-ssl/4WS_G474_Controller/blob/1100950374bee9db758e3361872e91e9140504e7/doc/records/2026-11/c610_gui_speed_20261119.md) · [PC通信計測](https://github.com/ibis-ssl/4WS_G474_Controller/blob/1100950374bee9db758e3361872e91e9140504e7/doc/records/2026-11/c610_can_timing_20261120.md)

## バスと車輪

| Mainの物理バス | ステア基板ID | 軸 | C610 ID | 電源基板 |
|---|---:|---|---|---|
| CAN1（FDCAN1） | 0 | M0=g0、M1=g1 | 1、2 | 接続なし |
| CAN2（FDCAN2） | 1 | M0=g2、M1=g3 | 3、4 | 接続あり |

Classic CAN、標準11 bit、各1 Mbps。電源基板の接続先は2026-11-21のユーザー指定でCAN2に確定。物理車輪位置と機体に対する正方向は組立状態で照合する。通常CANのIDはステアFWのFlashに設定した基板IDで決まる。[Atlas CANのIDと周期](design/atlas_can.md) · [Classicのペイロード](design/atlas_can_classic16.md)

## モーターデバッグの操作

SW7のコードを **3** に設定する。旧Orionのモーター試験の番号を採用し、現行基板のDIP_0～3を押下Lowのビット0～3として読む。モードに入ったら全ボタンを30 ms以上離す。OLED先頭行の `M3 MOTOR` に続けてモーターの状態を表示する。

| 操作 | 動作 |
|---|---|
| 5方向ボタンの中央を一度押す | 全4軸の操舵初期校正を開始する。ステアFWが各軸の保存上限と1.5 Aの小さい方、Duty上限20%を適用する。校正完了、30秒経過、他方向の押下またはモード離脱で終了する |
| 左／右を押し続ける | 全4軸の目標角度を−90°/秒／＋90°/秒で変更し、軸ごとの許容端で止める。各軸1.5 A・Duty 20%が上限 |
| 上／下を押し続ける | C610全4輪をそれぞれ＋5／−5ローターrpsへランプさせる。上限は各輪0.5 A。開始には全輪の操舵初期校正とC610帰還が必要 |

走行操作の符号はC610のローター回転方向を示す。走行中はOLEDに `M3 MOTOR DRIVE` を表示する。5方向ボタンは抵抗ラダーのため、操作時は1方向ずつ押す。ステアFWの保存電流上限や可動域が指令を許容しない場合は、ステアFWが指令を受理しない。

左右の解放で目標値の更新を止め、操舵はcoastにする。次の操作では保存した目標値から更新を再開する。再校正後の目標値には、ステアFWから読み出したAB実角を使う。上下の解放、モード離脱、帰還途絶、指令投入失敗時は保留中の周期指令を取り消し、両バスへ0 Aとcoastを送る。共通エラー `0x000`、AtlasのFAULT、Mainのbus-offはリセットまで出力禁止とする。

## 起動時の周辺基板リセット

Mainの電源投入・リセット後、CAN1／CAN2のC610グループへ0 A、ステアへcoastを送る。電源基板の接続先CAN2へ、旧Orionの `resetPowerBoard()` と同じ `0x001`、DLC 8、`5A A5 00 00 00 00 00 00` を送る。電源基板の再起動完了は応答で照合できないため、ここでは指令の送信投入までを確認する。

停止フレームを両バスへ投入し、電源リセットから300 ms経過すると、CAN2で昇圧・キッカーの充電停止を送って通常給電を開始する。ステア起動確認が失敗した場合はPowerOffへ切り替える。[送信条件と電源FWの挙動](design/orion_power_can.md#4wsの給電と停止条件)

電源リセット投入から300 ms後、各CANバスで保守offset 0/16を照会し、基板IDを照合して該当ステア基板へ既存の保守RPC RESET（opcode 31）を1回送る。各基板の応答を受けてから300 ms待ち、再起動後にFault値が0であることを読む。処理中は駆動を許可せず、確認失敗または起動から5秒で未完了なら駆動禁止を維持する。ステアの再起動後は操舵の初期校正が必要。

C610には公開CAN仕様で再起動指令が定義されていない。Mainは電流指令 `0x200` で0 Aを送る。 [RoboMaster C610公式ユーザーガイド](https://rm-static.djicdn.com/tem/17348/RoboMaster%20C610%20Brushless%20DC%20Motor%20Speed%20Controller%20User%20Guide.pdf)

## 実装条件と実機確認

- Atlas/C610のIDはバスとDLCで振り分け、Orionの重複IDを復号しない。CAN2の電源電圧は4/8バイトを受理する。
- 角度指令はメインループから2 ms間隔を目標に送り、C610速度PIDはTIM6の500 Hz周期を基準にメインループで実行する。C610は3サンプル以上、最終受信から50 ms未満、始動時に40 rpm以下を必要とする。Atlasの高速帰還は150 ms未満、校正通知は2.5秒未満を必要とする。C610は下記のSCUT方式を使用する。
- 各軸の許容範囲はステアFWのCAN保守RPC AXIS 7/8で得た両機械端から各30°内側。保守offset 0/16のいずれかへ読取りを試みる。両基板から範囲を取得できるまで角度操作を待つ。CAN保守RPCは範囲とAB実角の読取りに使用する。

### 実機結合の手順

1. [書き込み手順](development.md#st-link書き込み)でMainの構成、ELF、対象ST-Linkを照合する。車輪を浮かせ、CAN1／CAN2とステア基板ID・C610 ID・電源基板の接続先を確認する。PCが指令を出す試験とMainが指令を出す試験は切り替えて行う。
2. まず駆動せずに両バスを採取し、ステアの角度・校正通知、対象C610の帰還、CAN2の電源電圧を確認する。OLEDのSW7コード表示を確認し、UARTの受信数・破棄数・bus-offの基準値を記録する。
3. 中央で全軸を初期校正し、左右の角度指令、変化速度、各軸の許容端、解放時のcoastを確認する。次に上下またはRTTの全4輪速度試験で、車輪の正負方向、0 A指令と実際の停止を記録する。
4. 電源基板・OLED・UARTを含む構成で、モード離脱、帰還途絶、共通エラー時の停止を試験条件に応じて確認する。CANログでは両バスの停止指令、未使用スロットの0 A、帰還の最長間隔とMainの送信間隔を照合する。
5. 試験終了時は全ボタンを解放し、モーターデバッグを解除して停止を確認する。SWDによる診断RAM読取りは駆動・周期計測の終了後に行う。FW、基板、試験条件、ログ、結果は[検証記録](records/README.md)に残す。

## 再現用ツール

ステア温度の診断と、Mainを経由したステアFW更新の手順は[温度とステアFW更新](steer_fw_update.md)を参照する。

### MainのRTT

```powershell
openocd -c 'set MAIN_STLINK_SERIAL STLINK_SERIAL' -f ./Tool/openocd/openocd_main_rtt.cfg
```

`STLINK_SERIAL` を対象の番号へ置き換える。OpenOCDはCPUを止めずにRTTチャネル0を `127.0.0.1:19030` へ公開する。TCPで改行付きの `status` を送ると、RPMと指令電流、および `cal`（操舵校正）、`esc`（C610帰還）、`range`（操舵範囲）の4輪ビットマスクが返る。各マスクはbit 0～3がg0～g3に対応する。`boot` は周辺基板リセットの状態で、0が処理中、1が確認完了、2が失敗。

### RTT GUI

RTT対応のMain FWを動かし、MainのST-Linkを接続して起動する。GUIはTkを含むPythonを使う。STM32CubeProgrammerでプローブを列挙し、1台なら自動接続する。複数台ならボード名とシリアル番号を見て選び、「接続」を押す。起動後に配線を変えた場合は「再検索」を押す。

```powershell
uv run main-rtt-gui
```

GUIが選んだST-Link専用にOpenOCDを起動し、一時的なローカルポートを使ってMainのRTT応答を確認する。切断・終了時はGUIが起動したOpenOCDを終了する。ログは `build/hardware/main-rtt-openocd-*.log` に保存される。前節の手動OpenOCDはRTTスクリプト向けで、GUIで接続するときは同じST-Linkをほかのクライアントから解放しておく。

- SW7は実機で切り替える。GUIは実機のコードと方向ごとの機能を表示する。方向ボタンをクリックして押下・保持・解放するか、方向パッドにフォーカスして矢印・Enterで操作する。RTTからの試験操作にも既存のモード・帰還・Fault条件を適用する。
- 上位指令は極座標速度（種別3）と各輪速度・操舵角（種別5）を選択できる。並進速度は0～5 m/s、各輪周速度は±5 m/s。進行方向と目標方位は±360°で入力し、目標方位は共通パケットの±180°範囲へ折り返す。送信停止中はスライダを変更しても指令は送らない。連続送信中は次回送信から値とレートに反映し、直近でMainが受理した指令も表示する。
- 連続送信レートは50～200 Hz、初期値50 Hz。RTT応答待ちを最大4行に抑えるため、実際の受信レートはSWDとOpenOCDの応答に依存する。GUIはMainが集計した受信Hzを表示する。現行の上位指令はMainでの受理と診断表示まで。
- ボタンのRTT形式は `btn <SW7コード> <16進ビット>`。最初に `00` を受理してから押下を使える。物理ボタンまたは入力異常、SW7変更、FW更新、最終更新から150 ms、`btn off` でRTTボタン入力を解除する。GUIの「ボタン操作を解除」は、解放済みでも継続しているRTT起点の校正や充電許可を解除する。上位入力の状態照会は `input_status`。

### RTTスクリプト試験

以前のFWで転送後にOpenOCDがステアBIN内の `SEGGER RTT` を拾う場合は、搭載中のMainと同じELFの `main_rtt` を `arm-none-eabi-nm -S` で調べる。表示された16進アドレスに `0x` を付け、OpenOCDの `-f` の前に `-c 'set MAIN_RTT_ADDRESS 0x2001a098'` の形式で渡す。例のアドレスは搭載FWによって異なる。

全4輪を浮かせ、他の駆動指令元を停止し、モーターデバッグに入ってボタンを離した状態で試験する。RTTの `init` は全軸の校正要求を開始する。校正中はホストが `keep` を送り、500 ms途絶するとMainが停止する。校正時間の上限は30秒。

速度試験は `cal=F esc=F` と4輪の停止を確認して `drive+` または `drive-` を1回送る。駆動は最大2.2秒、目標は±300ローターrpm、指令上限は各輪0.5 A。`stop`、ボタン押下、モード離脱、帰還断でも停止する。

RTTと両CANを同時記録する例。`--extra can-capture` で `python-can` と `pyserial` を読み込む。CANRushアダプターの実装は `--steer-repo` で指定したステア側リポジトリから読む。

```powershell
uv run --extra can-capture debug-motor-rtt sequence `
  --can1 COM12 --can2 COM46 --steer-repo ../G474_SWCLDvier
```

`sequence` は `init`、`drive+`、`drive-` の順に実行し、完了条件に達しない段階で停止する。段階を個別に実行する場合は、`sequence` を対象のコマンドへ置き換える。ログは既定で `build/hardware/motor-rtt-YYYYMMDD-HHMMSS/` へ保存する。CANフレーム、ID 0の保守CANによる軸読取り、RTT送受信、結果の要約を収録する。保守offsetの既定は16で、0の場合は `--id0-offset 0` を指定する。

### C610のG0比較試験

全車輪を浮かせてSW7を3にし、RTT GUIなどの他の送信元を切断して実行する。G0のC610だけを正転300ローターrpmへ指令し、2.2秒後に0 Aで惰行する。`bench 0` ～ `bench 7` は旧PI＋FFの比較条件、`bench 8` は現在のSCUT方式。操舵出力は使用しないため、操舵の初期角を前提としない。基板の起動確認・ステアとC610の帰還、Fault、電源異常は通常どおり監視する。Mainは350 msのRTT更新途絶、物理ボタン操作、モード離脱で停止する。

```powershell
uv run --locked c610-bench --arm --repeats 3 --profiles scut baseline --output build/hardware/c610-scut
```

複数のST-Linkを接続している場合は `--serial` でMainを指定する。偶数回は条件の実行順を逆にする。`--profiles` を省略すると旧PI＋FFの8条件とSCUT方式の全9条件を測る。既存ログを保持するため、実行ごとに新しい出力先を指定する。CSVにはMainの時刻、速度の目標・帰還・フィルタ値、C610の電流帰還raw、P・I・D・FF・電流指令、G1～G3の帰還速度を保存し、`rtt.jsonl` に全送受信を保存する。保護停止した試行のCSVも保存し、以降の駆動は中止する。

### C610速度制御の500 Hz設計

MainのTIM6周期を基準に、各輪の最新有効なローターrpmを使ってPIDを演算する。車輪間の細かな受信時刻差は補正せず、全輪分の更新待ちも行わない。帰還の途絶判定は車輪単位で維持する。CAN指令は既存のバス別グループ形式を維持し、CAN送信とログ出力はメインループで扱う。

通常のボタン操作とRTTの `drive+`／`drive-` には、[SCUTのM2006設定例](https://github.com/SCUT-RobotIC/RC2026_R1)に基づく速度PIDを使う。Kpは0.030 A/rpm、Kiは0.00030 A/(rpm·s)、Kdは0.00005 A·s/rpm。誤差の絶対値が5 rpm未満ならPと積分をゼロにし、微分は目標の変化に反応させず実速度の差分から計算する。Pと候補Iの和で条件付き積分を判定し、Dを加えてから出力を制限する。Dフィルタの旧値重みは1 msの0.3から2 msの0.09に換算する。速度PIDにはCANの生rpmを使用し、FFと出力フィルタは使わない。300 rpm/sランプと±0.50 A上限はMain側の試験条件。

G0の無負荷正転でSCUT方式と旧PI＋FFを各3試行測定した。SCUT方式では回り始めが早く、電流指令は駆動フレームの約7割で上限に達した。[SCUT方式の実測](records/2026-11/c610_scut_20261122.md)

以下の表は `bench 0`（旧PI＋FF）で再現できる比較基準。

| パラメーター | 500 Hzでの初期設定 | 周期との関係 |
|---|---:|---|
| Kp | 0.00105 A/rpm | 誤差への比例係数。1 msから2 msに変えても係数に周期を掛けない |
| Ki | 0.002 A/(rpm·s) | 積分増分は `Ki × 誤差 × dt`。2 msでの1回分の係数は0.000004 A/rpm。誤差100 rpmなら1回0.4 mA、1 msでは0.2 mA |
| Kd | 0 A·s/rpm | 微分を使う場合は `Kd × 帰還差分 / dt`。2 msでは同じ差分に対する1回分の係数が1 msの半分。G0の瞬間的な速度帰還の跳びを踏まえ、初期設定は0 |
| FF | 固定0.13 A、速度係数0.0000273 A/rpm | 速度指令から算出するため周期による倍率は不要。300 rpmでは固定分と速度比例分の合計が約0.138 A |
| 目標速度ランプ | 300 rpm/s | 2 msで0.6 rpm、1 msで0.3 rpm。0→300 rpmのランプ時間は1秒 |
| 積分・指令電流の上限 | ±0.25 A・±0.50 A | 電流の上限値に周期による倍率は不要。飽和を深めるときの積分を止める |
| 帰還LPF・出力LPF | 有効なCAN帰還ごとに新値重み0.5・出力LPFなし | 帰還LPFの更新周期はCAN受信周期。将来2 msの周期演算側へ移す場合、帰還間隔が1 msなら同じ時定数の新値重みは `1 - (1 - 0.5)^2 = 0.75` |

[SCUT-RobotICの速度PID](https://github.com/SCUT-RobotIC/RC2026_R1/blob/Ver2_main_final/H7_STD/UserApp/drivers/newMotor/pid.hpp#L77)は積分に実時間を掛け、微分差分を実時間で割る。この形式では、入出力の単位が同じであれば物理単位のゲイン自体に周期比を掛けない。サンプル当たりの積分係数・微分係数を直接保存する実装では、1 msから2 msへの変更でそれぞれ2倍・半分にする。公開例は電流出力の表現やモーター・機構が異なるため、Mainの初期値は[G0の実測](records/2026-11/c610_g0_profiles_20261121.md)で比較に使った既存PI＋FFを採用する。

G0で100 Hz時の記録と比較し、整定時間、ピーク、最大指令電流、CAN送信間隔を確認した。整定判定は目標±5%内が100 ms継続する区間で比較した。RTTの応答ログは10 ms間隔とし、試行ごとの指令フレーム投入回数・未処理周期数・投入間隔を別に記録する。[500 Hz実機結果](records/2026-11/c610_500hz_20261122.md)

### USB-CANと帯域試算

- ステア個体やC610の切り分けにはステアリポジトリ側の既存GUIを使用する。Mainによる出力とPC代役による出力は切り替えて使う。両基板・USB-CANの識別、操舵、C610速度調整と停止手順は[ステア側のGUI・CLI手順](https://github.com/ibis-ssl/4WS_G474_Controller/blob/1100950374bee9db758e3361872e91e9140504e7/doc/guides/debug_gui_cli.md)を参照。
- Mainの結合時は別のUSB-CANを受信監視に使い、CANRushで両バスを同じCSVに採る。既にCANRush Serverへ接続したバスを取得する例。出力先はMainFWのルートからの相対パス。

```powershell
New-Item -ItemType Directory -Force ./build/hardware | Out-Null
canrush --server 127.0.0.1:49000 capture --all-buses --duration 12s --output build/hardware/atlas.csv
uv run analyze-atlas-can build/hardware/atlas.csv --output build/hardware/atlas-report.json
uv run estimate-atlas-can --c610-command-hz 500
```

帯域試算の500 HzはMainのモーターデバッグでのC610指令周期。出力は `classic16_pair` の行を参照し、電源なしの `bus A` をCAN1、電源ありの `bus B+power` をCAN2のモデルとして読む。以前の100 Hzと比較する場合は `--c610-command-hz 100` を指定する。

`analyze_atlas_can.py`はオフラインでCANRushのフレームCSVを解析する。バス／ID／DLCごとの件数、平均Hz、P99・最大間隔、50 ms以上の回数、主要帰還の最終値をJSONに出す。`board_buses`はDLC 8の`0x230/0x232`から推定した候補で、Flash IDの読戻しではない。該当IDの複数バス出現、`shared_board_bus`、`bus_matches`、`missing_periodic_ids`を照合する。監視時間が短いと低速通知を取り逃す。C610の実電流はraw値。間隔はPCのCSV時刻（通常ミリ秒単位）で、CAN線上のタイミングやフレーム欠落の保証には使えない。
