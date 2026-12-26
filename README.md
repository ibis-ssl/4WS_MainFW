> **開発先を [ibis-ssl/robots](https://github.com/ibis-ssl/robots/tree/main/atlas/main) に移しました。** 変更・不具合報告・最新の資料の確認には移行先を使ってください。

# 4WS_MainFW

[Radxaからの更新](doc/atlas_update.md)では、両スロットと各CAN基板の版を確認できます。ステアは従来方式とOrion互換CAN更新に対応します。

STM32G474RET6を使用するRoboCup SSL用4輪ステアリング機体のメイン制御ボード向けファームウェアです。STM32CubeMXが生成した初期化コードとCMakeプロジェクトを土台にしています。

機体内部の高速なフィードバック制御と単純なモード切替を担います。上位SBCとの暫定通信にはJ13のOrion互換UART（1 Mbps・8N1）を使います。通常モードではCM4からのコマンドに従って動作し、出力デバッグモードではボタン操作でアクチュエーターを動かす方針です。指令は共通コマンド、帰還は共通128バイトfeedbackを採用する[設計案](specs/proposals/control_modes.md)があります。[暫定UART仕様](doc/cm4_uart.md)に実装範囲を、[概要](doc/overview.md#通信仕様と実装状況)に将来のSPI案を記載しています。

Classic CAN転送と旧電源基板通信、Orion形式のCANテレメトリー受信、ICM-20602の加速度・角速度・温度取得、SH1106（128x64）の診断表示、UART4デバッグ、Hz指定ブザー、旧HW互換のADCユーザーSWを実装しています。モーターデバッグモードではMain上のボタンからAtlas操舵とC610の速度制御を行えます。J13のUART送受信と[操舵初期化キャリブレーション](doc/atlas_bringup.md#j13で操舵を初期化キャリブレーション)は[実機確認済み](doc/records/2026-12/network_steer_init_20261211.md)です。SW7=0～2で[ネットワーク極座標操作](doc/atlas_bringup.md#j13で極座標手動操作)と[Mode 5 A1](doc/atlas_bringup.md#mode-5-a1)に対応します。低速試験で回転数の振動があり、接地走行は未確認です。通常AI指令による走行とSPI転送は未実装です。

モードスイッチSW7のコードを **3** に設定し、ボタンを一度すべて離します。中央を一度押すと全4軸の初期化キャリブレーションを開始します。左右を押している間は、各軸の許容範囲内で目標角度を毎秒90°ずつ変えます。上／下ではC610全4輪を正／負方向へ回します。CAN1にステア基板ID 0とC610 ID 1・2、CAN2にステア基板ID 1とC610 ID 3・4、電源基板を接続します。[操作と確認手順](doc/atlas_bringup.md#モーターデバッグの操作)

車輪を浮かせた状態でG0だけの速度制御を比較する場合は `uv run c610-bench --arm` を使用します。[比較試験の手順](doc/atlas_bringup.md#c610のg0比較試験)

速度パッドで並進・旋回の入力を実機へ送る場合は、新しいMain FWと `uv run main-rtt-gui` を使い、SW7を **2** にします。機体加速度上限は0.1～20.0 m/s²で設定でき、進行方向の減速には最大1.2倍を適用します。RTT手動駆動のC610電流指令の上限は各輪±10 Aです。Main FWは重心高30 mm、摩擦係数2.0と、バッテリー電圧・各輪のローター回転数から求めた駆動可能電流を使って、参照加速度を調整します。[実機の手動操作](doc/atlas_bringup.md#rttで機体を手動操作)

CANはVIO修正後の2026-10-09に両バスの実機受信とOrion形式の解析を確認しました。CAN2では受信キュー満杯による破棄が継続しており、負荷時の取りこぼし対策が残っています。OLEDはSDA=PB7・SCL=PA15（J18-3）で、内部プルアップのまま50→100→200→400 kHzへ段階的に上げ、400 kHz設定で60秒間の画面転送エラー0・約10回/秒の更新を確認しました。現在は400 kHz設定です。実際のSCL周波数・立上り時間の波形確認は未実施です。IMUは実機取得を確認済みです。[Visionで補正した機体方位](doc/cm4_uart.md#機体方位の補正)のJ13帰還はホスト試験で確認しました。

400 kHz設定・Debug FWの実測では、LCDの全画面描画は平均約0.31 ms、I2C同期送信の合計は約31.04 ms、描画開始から全画面転送完了まで約37.60 msです。計測条件と再読取りは[OLED計測](doc/peripherals.md#oled描画転送時間の計測)を参照してください。

[LEDの状態表示](doc/drivers.md#ledの状態表示)でJ13、CAN1、CAN2、電源基板の疎通を確認できます。未受信・途絶時は消灯し、正常時は1秒ごとに250 ms、異常時は200 msごとに100 ms点灯します。

追加SW（PC13～15）は内部プルアップを設定済みです。5方向ボタンのビット割当はbit 0から中央・下・右・上・左です。OLEDはSW7の `0～2` で共通の上位制御診断を表示し、左右で分類、上下で詳細を選び、中央で概要に戻ります。[9分類・29画面](doc/design/local_modes_oled.md#上位画面の操作と一覧)のうち、異常履歴・CAN受信詳細・Orion互換受信では中央長押しで表示項目を選びます。`3～9` は各試験・保守の固定画面です。上位の詳細ページで基板のFW識別情報と操舵キャリブレーション値を確認できます。4.1で各軸の温度と各ステア基板の電圧、5.3で電源基板と両ステア基板の電圧、[バッテリー参照値](doc/power_bringup.md#バッテリー電圧の参照)を確認できます。[SW7とOLEDの表示設計](doc/design/local_modes_oled.md)

PCのRTT GUIは `uv run main-rtt-gui` で起動し、ST-Linkが1台なら自動接続します。手動操作では接続中のDualSenseを自動検出して優先します。並進は左スティックまたは十字キーで操作できます。DualSenseの速度上限と外周速度の初期値は各3.00 m/sです。実機SW7に応じた5方向ボタン操作と、単発・連続の上位指令も送れます。速度は最大5 m/s、進行方向は±360°、送信レートは50～200 Hz（初期値50 Hz）。[RTT GUIの起動と操作](doc/atlas_bringup.md#rtt-gui) · [PCツール一覧](Tool/README.md)

RTT GUIの「計測」では、IMU・マウス・車輪を個別に有効化でき、計測中のデータを `build/hardware/measurement-*` 以下のCSVに自動保存します。[計測とログ](doc/peripherals.md#rtt-guiの計測とログ)

IMUの専用コマンドでも公称500 HzのCSVを記録できます。`uv run --locked record-imu-rtt --seconds 15` を使用します。[IMU記録手順](doc/peripherals.md#rttで走行中のimuを記録)

[モーターの温度異常](doc/drivers.md#モーターの温度異常)と[J13通信断時の自動再起動](doc/cm4_uart.md#通信断と自動再起動)に対応しています。UART4の `0`、`j`、`7`、`8`、`t`、`f` で[診断値](doc/drivers.md#診断値の読み方)を確認できます。

通常モードの機体制御用入口はTIM6割り込みから500 Hz（2 ms）で呼びます。モーターデバッグの車輪速度制御もこの周期を基準とし、PID演算・CAN送信とUART4の10 Hz状態表示はメインループで実行します。UART4は空白で列幅を揃え、各ページの周期表示を200 byte以内の1行に収めます。`3` の `KICKER` ページでCAN2電源基板の電圧、電流、温度、出力状態、最新Faultを確認できます。

ユーザーコードは`Application/`に配置します。実装仕様とAPIは[基礎ドライバ](doc/drivers.md)、追加機器は[CAN・IMU・OLED](doc/peripherals.md)、配置方針は[コード階層](doc/architecture.md)を参照してください。Main起動時は電源基板とステア2基板へ再起動を要求し、C610へ0 Aを送ります。電源基板には昇圧・キッカーの充電停止を送り、通常給電はCAN2のPowerOnで維持します。[ブザー](doc/drivers.md#ブザー)は起動時に4音、初回給電時に6音が鳴ります。[起動時の周辺基板リセット](doc/atlas_bringup.md#起動時の周辺基板リセット) · [検証記録](doc/records/README.md)

IMUは起動時にジャイロZ軸を静止キャリブレーションします。UART4の `ODOM`（`5`）でキャリブレーションの進捗と補正後の角速度、`MOUSE`（`4`）でCAN2のマウスセンサー単独の累積変位を確認できます。表示距離は400 CPIでの暫定換算です。[センサーの実装仕様](doc/peripherals.md)

BATT_Vは10 kΩ/1 kΩ分圧（電池電圧はADC端子電圧の11倍）です。BATT_V取得は未実装で、機器間の通信条件と未決事項は[specsの設計案](specs/proposals/control_modes.md)で管理します。

CAN、デバッグUART、ブザー、ユーザーSWなどは旧世代と同等にできる部分を同等仕様にする方針です。[ドライバ互換調査](doc/driver_compatibility.md)に、旧ソースだけで実装できる範囲、現行設定との差分、新基板で確認する項目を整理しています。

## クイックスタート

Windows PowerShellでプロジェクトルートから実行します。

```powershell
git submodule update --init --recursive
powershell -NoProfile -ExecutionPolicy Bypass -File ./Script/build.ps1 -Configuration Debug
```

成果物は`build/Debug/`に生成されます。Releaseビルド、クリーンビルド、書き込み方法は[開発手順](doc/development.md)を参照してください。

## 文書

ステア基板と電源基板のFW更新には[共通の96 KiBのRAM領域](doc/steer_fw_update.md#接続と責務)を使い、1台ずつ更新します。Mainと周辺基板をRadxa経由で更新する場合は、[A/B構成の初回導入](doc/atlas_update.md)を参照してください。

ステア温度の読取りとステアFW更新はPCからMainのRTTで操作できます。更新のデータ・状態管理は将来のCM4接続からも呼び出せるAPIに分離しています。 [温度とステアFW更新](doc/steer_fw_update.md)

[文書案内](doc/README.md)から現行仕様と作業手順を参照できます。現在の未確認事項は[実装・検証計画](doc/implementation_plan.md)にまとめています。

複数レイヤー・リポジトリにまたがる通信契約は、submoduleの[共通仕様](specs/README.md)を参照します。未実装の4WS通信・制御案は[設計案](specs/proposals/README.md)、このFWの対応範囲・差異・内部実装・検証結果は`doc/`で管理します。[管理境界](doc/specs_migration.md)と[仕様の取得・更新手順](doc/development.md#共通仕様リポジトリ)を参照してください。

上位・安全・互換性の契約はspecsを参照します。AtlasのCAN ID・payload・周期・バス割当は[本repoのCAN詳細案](doc/design/atlas_can.md)と[ID一覧](doc/design/atlas_can_ids.csv)を正本とし、ステアFW・specsから参照します。ステア基板とPC側で2基板・C610混在を確認し、Main側にはモーターデバッグを実装しました。Mainとの実機結合は未検証です。[Atlas／C610結合開発](doc/atlas_bringup.md)を参照してください。

| 文書 | 内容 |
|---|---|
| [Atlas／C610結合開発](doc/atlas_bringup.md) | 2バスの割当、ステア側の確認結果、Main実装の着手順、CANキャプチャ診断 |
| [Atlas CAN帯域・FD比較](doc/design/atlas_can_bandwidth.md) | 2バス構成の負荷と計算条件。FD案は非採用の比較履歴 |
| [状態・基板制御・キャリブレーション通知案](doc/design/atlas_steering_control.md) | coast停止、通信復帰、HW故障ラッチ、SPI操舵角、要求状態と1 Hz通知の実装済み形式 |
| [Classic 2軸16 bit集約](doc/design/atlas_can_classic16.md) | 目標＋電流/Duty上限を2軸8 byteへ同送。Mainのデバッグでは角度指令を使用 |
| [共通仕様との管理境界](doc/specs_migration.md) | specsとFW側の管理範囲、共通コマンドと未実装範囲 |
| [概要](doc/overview.md) | ボードの役割、動作モード、旧世代の参照先、現在の実装状況 |
| [コード階層](doc/architecture.md) | 責務・依存方向、旧世代からの整理、ドライバ実装方針 |
| [ドライバ互換調査（履歴）](doc/driver_compatibility.md) | 2026-09-13時点の旧ソース調査。現在の仕様は基礎ドライバ・CAN・IMU・OLEDを参照 |
| [基礎ドライバ](doc/drivers.md) | 現在の実装仕様、API、DMA・IRQの管理、[UART4のページとキー操作](doc/drivers.md#uart4デバッグ) |
| [電源基板の操作](doc/power_bringup.md) | 電源監視、キッカー／ドリブラー試験、マウス帰還、RTT経由の電源FW更新 |
| [CAN・IMU・OLED](doc/peripherals.md) | Orion受信形式、ICM-20602取得、SH1106診断表示、SWD読取り |
| [ハードウェア](doc/hardware.md) | 周辺HWの定義、SW・DIPの回路図対応とIO設定、MCU・クロック・周辺機能の現行設定 |
| [開発手順](doc/development.md) | ビルド、成果物、書き込み、CubeMX再生成 |
| [ST-Linkの復旧](doc/stlink_recovery.md) | USB通信エラー、SWD・RTTの再接続 |
| [VS Codeの確認記録](doc/vscode.md) | コード解析設定、拡張機能の監査結果と未確認範囲 |

周辺機能の設定値は生成コードと`4WS_MainFW.ioc`から読み取った現状です。回路との整合、通信相手との仕様、実機動作は別途確認が必要です。

VS Codeのコードブラウズは、ワークスペースでC/C++ IntelliSenseを有効にし、Debugの`compile_commands.json`とArm GCCを使用する設定です。最初に`Build: Debug`を実行してください。設定・定義ジャンプ・補完の確認方法は[VS Codeの手順](doc/development.md#vs-code)を参照してください。

C/C++解析はMicrosoft C/C++へ統一し、このワークスペースではSTM32Cube clangdとSTのIntelliSense自動設定を停止しています。その他の拡張の有効状態とデバッグ拡張の無効設定は[拡張機能の確認](doc/vscode.md)に記録しています。
