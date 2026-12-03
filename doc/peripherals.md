# CAN・IMU・OLEDの取得と診断

2026-10-08のユーザー指定により、CANにはOrion_CM4相当のダミー、IMUには旧Orionと同じ機器、I2CにはSH1106の128x64 OLEDが接続されているものとして実装した。旧参照ソースは`C:/Users/hiroyuki/STM32CubeIDE/workspace_1.17.0/G474_Orion_main/Core/Src/can_ibis.c`と`icm20602_spi.c`。実装と実機検証結果を区別し、結果は[開発手順](records/development_history.md)へ記録する。

## CAN受信

IDの用途・バイト配置・型・単位の正本は[Orion CAN契約](../specs/common/orion_can.md#テレメトリー)。以下は本FWのデコーダー対応範囲と値の保持方法を示す。AtlasのCAN接続先・バス・操舵軸への割当とwire形式案は[MainFWのCAN詳細](design/atlas_can.md)で管理する。上位の輪番号の意味・制御責務はspecsを参照し、接続仕様とは区別する。

`Protocol/orion_telemetry`が共通契約の配置を復号し、`Device/orion_can`がバス別・ID別の最新値と受信時刻を保持する。`app_process()`はAtlas/C610や電源診断の専用フレームを先に取り分け、その他をOrion解析へ渡す。共通エラー `0x000` は停止判断と電源診断の両方で扱う。Orion解析は通常8 byteで、マウス `0x241` は6 byteも受理する。NaN/Infは拒否する。[電源基板の受理条件](drivers.md#電源基板)

| 対応ID | デコーダーの分類 |
|---|---|
| 0x000–001 | `ORION_ERROR` |
| 0x200–204 | `ORION_ENCODER` |
| 0x210–216 | `ORION_VOLTAGE`（負値も拒否） |
| 0x220–223 | `ORION_MOTOR_TEMP` |
| 0x224 | `ORION_POWER_TEMP` |
| 0x230–234 | `ORION_CURRENT` |
| 0x240 | `ORION_BALL` |
| 0x241 | `ORION_MOUSE` |
| 0x500–503 | `ORION_PARAMETER` |

旧コードの機体補正であるエンコーダー角度の符号反転は行わず、パケットの値を維持する。4WSの輪・基板へのID割当は別途確定する。`orion_can_read(bus, id, now, max_age_ms, &sample)`は最新値が指定年齢以内ならtrue。falseの場合も、有効な引数なら`received`で未受信と古い値を区別できる。受信状態はmain専用で、制御IRQへ直接渡していない。タイムアウト時の機体停止判断は今後実装する。アクチュエーター指令は自動送信しない。

## ICM-20602

`Board/board_imu_spi`がSPI1（PA5/6/7）とPA4の`SPI_IMU_CS`を使用する。旧OrionのSPI1 Mode 0・CS Low選択を採用し、WHO_AM_Iの0x12を確認してから設定する。旧コードのコメントにある0x68は期待値として使用しない。[TDKのデータシート](https://invensense.tdk.com/wp-content/uploads/2020/11/DS-000176-ICM-20602-v1.1.pdf)を参照。

- `imu_init()`は状態を初期化し、`imu_process()`がmainで識別、リセット、100 ms待機、設定と読戻し、100 ms待機、取得を進める。
- 加速度±2 g、角速度±1000 dps。DLPF設定1、SMPLRT_DIV=1でセンサーの指定出力周期は500 Hz。センサー内FIFOに加速度3軸・温度・角速度3軸を14 byteずつ格納し、mainは2 ms以上の間隔で最大8点をまとめて読み出す。
- 加速度はm/s²、角速度はdeg/s、温度は`raw / 326.8 + 25` °C。既存の生値と換算値はセンサー座標系の未補正値。補正後のZ軸角速度は `gyro_z_corrected_dps` で別途取得でき、`valid` と `gyro_z_calibrated` がともに有効なときに使用する。
- 起動・センサー再初期化時は、Orionと同様に静止中のジャイロZ軸の平均をバイアスとして求める。設定後の新規サンプルを1,000点蓄積する（500 Hzで約2秒）。Z軸の絶対値が約10 deg/s、蓄積中の最大値と最小値の差が約2 deg/s、または取得間隔が100 msを超えると蓄積をやり直す。校正中もmainのCAN処理とIMUの生値取得を続ける。ゆっくりした一定の旋回は検出できないため、校正完了までは機体を静止させる。
- 最終取得から100 ms超は`imu_get_status()`のvalidをfalseにする。識別・転送・設定読戻し失敗は無効化し、1秒後に再試行。data-readyが1秒超停止した場合も再初期化する。
- SPI転送は2 msの有限タイムアウト、main専用。FIFOが満杯で新規サンプルを書けずオーバーフローを検出した場合、取得を無効にして異常回数を加算し再初期化する。モニター画面には最新値を渡し、RTT記録中はFIFOから回収した各サンプルを配信する。
- 現行FSYNCは入力として維持し、旧ソースのGPIO出力操作は移植しない。IMUのINT端子やFSYNCをIRQ入力として使用しない。

`.ioc`と生成SPI1初期値の16分周（10.625 MHz）は変更せず、Boardが動作開始時に32分周（5.3125 MHz）へ再設定する。ICM-20602のSPI上限10 MHzを超えないための実行時設定である。生成コードは変更していない。CubeMX再生成後も`Application/`、ルートCMakeの登録、USER CODE内のApp呼出しを保持すれば適用される。

### RTTで走行中のIMUを記録

対応するMain FWを書き込み、`uv run main-rtt-gui` を起動し直してST-Linkへ接続する。走行操作はGUIで行い、別のPowerShellから同じOpenOCDのIMU専用ch1へ接続して記録する。

```powershell
uv run --locked record-imu-rtt --seconds 15 --output build/hardware/imu-run.csv
```

`--seconds` の既定は10秒。`--output` を省略すると `build/hardware/` に時刻付きCSVを新規作成する。GUIを使わない場合は `--serial STLINK_SERIAL` を指定するとツールがOpenOCDを起動する。既存GUIと併用する場合は `--serial` を省略する。OpenOCDのローカルTCPは操作用ch0と記録用ch1（19031）を公開する。記録ツールはch1の配信開始・終了だけを要求し、走行指令を送らない。

CSVには連番、Main起動からの推定時刻 `main_ms_est`、IMU異常累計、加速度・角速度・温度の生値、加速度のm/s²換算値と角速度のdeg/s換算値を記録する。推定時刻はFIFOを回収した時刻と2 msの公称間隔から計算する。サンプル間隔の解析には連番も併用する。加速度はセンサー座標の比力で、機体軸への変換と重力補正は後処理で行う。記録終了時には取得レートと連番欠落、IMU異常の変化を表示する。停止実機で測った取得レートと走行時の未確認項目は検証記録を参照する。[500 Hz RTT記録の確認](records/2026-12/imu_rtt_500hz_20261204.md)

## マウスセンサー単独のオドメトリ

- CAN2の電源基板から届く `0x241`（DLC 6または8）の符号付き相対X/Yを受信ごとに一度加算する。積算時はOrionのマウス座標に合わせて両軸の符号を反転し、Main起動時を原点として64ビットのカウントで保持する。`quality` は診断値として表示する。
- `app_power_features_mouse()` は最新フレームと累積カウント・暫定変位を返す。最終受信から200 msで戻り値が無効になり、その間の累積値は保持する。受信再開後は新しいデルタから積算を続ける。通知には連番や累積値がなく、受信できなかった分は復元できない。
- 距離はADNS-3080のリセット時分解能400 CPI（`25.4 / 400 mm/count`）で暫定換算する。参照した電源FWの `init_ADNS3080()` は書込みビットと `Configuration_bits` のアドレスをANDしており、1600 CPI設定をコードから確認できない。実機で分解能、設置方向、床面での距離スケールを確認する。[ADNS-3080データシート](https://s3.amazonaws.com/snapeda/datasheet/ADNS-3080_Avago.pdf)
- センサー軸方向の移動量として積算する。機体が旋回すると各デルタの向きが変わり、センサー取付位置の回り込みも含まれる。固定座標での位置を得るには姿勢と取付位置による補正が必要になる。

## SH1106表示

`Board/board_oled_i2c`がI2C1（PB7 SDA / PA15 SCL）を使用。SCLはユーザー提示の回路図・基板のJ18-3に合わせてPA15へ修正した。7 bitアドレス0x3C、0x3Dの順でACKを確認し、応答したアドレスにSH1106初期化を行う。ACKだけではコントローラー型番は識別できないため、SH1106であることはユーザー指定を前提とする。[SH1106データシート](https://www.displayfuture.com/Display/datasheet/controller/SH1106.pdf)に従い、ページ位置指定・内部DC-DC設定を使用する。

- 128x64、8ページ、列オフセット2、5x7英大文字・数字・記号による8行×21文字の診断表示。列オフセットと向きはモジュール依存で、実表示で確認する。
- `oled_begin()`で画面を消去、`oled_text(row, column, text)`で描画、`oled_commit()`で送信開始。送信中は次のbeginを拒否し、バッファを固定する。
- `oled_process()`は1回につきページ位置指定または8 byteのデータ転送を1回だけ行う。1画面は位置指定8回＋データ128回＋表示ON1回。転送の間にIMU取得とCAN回収を挟む。
- 最初の画面送信完了まで表示OFF。2026-10-08の追加指定により、外部プルアップ未実装の基板を内部プルアップで疎通確認する。BoardがPB7/PA15をAF4・open-drain・内部プルアップへ設定し、2026-10-10の段階試験後はI2C1のTIMINGRを0x60400D28（PCLK1=170 MHz専用、400 kHz設定）へ変更する。転送タイムアウト25 ms、ACK確認3 ms。IRQからの転送を拒否する。
- 失敗時はready/busyを解除してエラー計数、Appが1秒ごとに再検出する。非接続でもCAN・制御入口・UARTの起動を継続する。

Appは約100 msごとに画面生成を試みる。送信中は更新を省略するため、実際の更新頻度はI2C速度とmain負荷に依存する。SW7に応じたページの内容は[SW7とOLEDの表示設計](design/local_modes_oled.md)を参照。温度・Orion解析受理数・ADC生値は従来の診断RAMに保持し、ADC生値はUART4でも確認できる。

内部プルアップは疎通確認用で、波形・立上り時間・通常運用の仕様適合は未検証。50/100/200/400 kHz設定で転送エラー0を確認し、400 kHz設定では60秒間で597画面、約10回/秒の更新を確認した。画面生成の100 ms周期は維持する。実際のスイッチ操作から表示までの遅延は未測定。

タイミング値はCubeMX 6.15の計算処理でPCLK1=170 MHz、アナログフィルター有効、DNF=0、立上り100 ns・立下り10 nsを仮定して算出した。仮定は実測値ではない。`.ioc`・生成コードとBoardのTIMINGR=0x60400D28は一致させた。生成GPIOはGPIO_NOPULLのままで、`board_oled_i2c_init()`が内部プルアップを適用する。CubeMX再生成後はTIMINGR、PCLK1、フィルター、Boardのpull設定を照合する。

SCLのPA15への変更は`.ioc`のピン一覧・I2C1_SCL割当と、生成`Core/Src/i2c.c`のGPIOAクロック・初期化・解除へ同期して反映した。CubeMX本体による再生成は未実施。再生成後はPB7/PA15のAF4設定とBoardの内部プルアップ設定を照合する。

CANはユーザーによるVIO修正後、2026-10-09にダミーから両バスの受信と解析を確認した。CAN2では20フレームのソフトウェアRXキュー満杯による破棄が継続した。OLEDの同期転送時もIRQ受信は継続し、mainのキュー回収は転送完了後になる。Atlas/C610結合時に受信破棄を再計測する。実機で受信した0x215/216のDLC=4は電源電圧状態へ反映する。現在の電源基板の接続先はCAN2で、当時の収録にあった0x244も電源状態として専用処理で復号する。

## OLED描画・転送時間の計測

`board_cycles()`は制御タイマー起動時に有効化したDWTを読む。`oled_begin()`の画面消去開始から`oled_commit()`までを描画時間として測り、文字列整形・スイッチ入力取得を含める。送信はBoard内で`HAL_I2C_Master_Transmit()`の前後を測る。`oled_process()`の実行時間合計にはHAL送信待機を含む。commitから137トランザクション完了までの経過時間は、その間のmainの別処理も含む。

起動後の成功64画面を`oled_timing_samples`に保存し、`oled_timing_count=64`で保存を止める。エラー画面は保存しない。最初の画面の転送は制御タイマー起動後に始まるため、DWTが有効な状態で測れる。OLED再初期化では記録を消去しない。再計測にはMCUをリセットする。従来の144 byte診断構造体は変更していない。サンプルRAMは1,536 byte。

`uv run read-oled-timing` はELFのシンボルから記録と `SystemCoreClock` を読み、msへ換算して最小・平均・最大と生サイクル値をJSONへ保存する。64画面保存後に短時間CPUを停止して読み、終了時は再開する。測定には読み取り時のCPU停止時間が混入しない。

2026-10-10のDebug FW、400 kHz設定、128x64全画面、2回目の64画面の実測は、描画平均0.305 ms、HAL同期送信合計31.041 ms、OLED転送処理合計31.358 ms、描画開始から全画面転送完了まで37.599 ms。通信以外の描画・送信処理は差分で約0.623 ms、mainの別処理と計測記帳などの間隔は約5.935 ms。2回の起動で近い値を確認した。画面更新間隔100 ms自体はこれらの計測に含めない。

DWTは割込みを無効にせず読むため、各値には区間中の割込み時間と計測の影響が含まれる。HAL同期送信時間はHAL処理と完了待機を含み、純粋なSCL波形の時間やLCDの内部走査・画素反映時間は測定していない。これらを厳密なCPU専有時間とは扱わない。詳細な条件と再読取りコマンドは[検証記録](records/development_history.md)を参照。

## SWDからの診断読取り

`App/app_monitor`の`app_monitor_status`を約100 msごとに更新する。magic=0x34575331、sequenceは更新中が奇数・完成が偶数。CAN受信・破棄・FIFO喪失・bus-off、IMU生値、OLEDフレーム数、SW、制御タイマーの計数を収録する。last_idは受信の都度更新するため、診断読取りは短時間CPUを停止して行う。

書き込んだELFと同じファイルを指定する。例のシリアル番号は実際のST-Linkへ置き換える。

```powershell
uv run read-monitor --serial 002D00373033510635393935 --elf build/Debug/4WS_MainFW.elf --output build/hardware/monitor.json
```

PythonはArm nmでシンボル位置を求め、CubeProgrammerのHOTPLUG・1 MHz SWD接続でCPU停止、RAM保存、再開を行う。JSONと同名の`.bin`を保存する。`--nm`、`--programmer`でツール位置を指定可能。診断構造体の版・サイズとsequenceを確認するが、FW全体の一致を保証する検証ではない。CPU停止は周期に影響するので、ジッターや周期精度の測定には使用しない。USB通信が切れた場合はCPU再開も保証できない。
