# J13の上位UART通信

暫定の上位通信にMainのJ13を使う。Main側はLPUART1の **PC0 RX／PC1 TX、1,000,000 baud、8N1、フロー制御なし**。接続先SBCの機種・ポートは固定しない。実機結合時は両端の信号レベル、TXとRXの交差、共通GNDを確認する。デバッグ端子はUART4を使う。

`mother_4steer_v3`のJ13は1番がGND、2番がMain RX（PC0、`CM4_TX`）、3番がMain TX（PC1、`CM4_RX`）。Radxa ZEROのUART_AO_Bを使う場合、J13の1・2・3番をそれぞれZEROの物理ピン9・11・7に接続する。

| 方向 | フレーム | 実装 |
|---|---|---|
| SBC → Main | [Orion互換72 byte指令](../specs/common/control_packet.md#cm4main-パケット72-バイト) | `0xFE`で同期し、byte 0～70の加算チェックサムを検証。64 byte本体を既存の`UPPER_CM4`入力へ渡す。種別3・5は既存の上位入力判定に従う。`FWVR`／`FWUP`は走行入力から除外。A/B構成で[Atlas保守要求](atlas_update.md)だけ別処理 |
| Main → SBC | [共通128 byteフィードバック](../specs/common/feedback_packet.md)＋[駆動状態通知](../specs/common/drive_status.md) | `AB EB`（4WS）、CRC-8/ATM、最後に受理したJ13指令の`check_counter`、TX登録数を格納。[制御診断](../specs/common/drive_status.md#atlasの制御診断)と[操舵範囲](../specs/common/drive_status.md#atlasの操舵範囲)を加えた208 byteのDMA送信とし、メインループから8 ms間隔を目標に送信。DMA送信中または周辺基板のFW更新中はその回を見送る |

RXはDMA1 Channel3の512 byte循環バッファ、TXはChannel4の専用バッファを使う。LPUART1と両DMA IRQはBoard側が管理する。受信欠落・UARTエラー後は途中のフレームを破棄する。フレーム検証・入力の公開・フィードバックの生成はメインループで行う。

現行フィードバックには、機体方位、取得済みの電源電圧・温度・Fault、ボール検知、マウス品質、C610ローター回転数と操舵角・温度を格納する。未取得・期限切れの一部の浮動小数点値と未実装の位置・オドメトリにはNaN、無効な操舵角には`0xFFFF`を使う。未実装の整数値は0で送る。マウスの変位はセンサー軸の積算値のため、共通帰還の位置・速度には流用しない。

入力元の優先順位は既存のRTT優先と250 msの鮮度判定を使う。RTTの失効後は新たなUART指令から上位入力を選ぶ。[操舵初期校正](../specs/common/control_packet.md#atlasの操舵初期校正)はUART入力の立ち上がりを監視し、RTTの初期校正と同じ開始条件を使う。継続と中止は[停止判定](../specs/common/safety_stop.md#atlasの操舵初期校正)に従う。SW7=0～2の[極座標手動操作](atlas_bringup.md#j13で極座標手動操作)は専用フラグ付きMode 3または[Mode 5 A1](../specs/common/control_modes.md#four_wheel_steering_target_mode-5)を使う。各輪速度形式は通信確認専用。通常AI指令からの走行は未実装。[J13更新](atlas_update.md)・[実装・検証計画](implementation_plan.md)

## 機体方位の補正

起動時のZ軸校正が完了すると、その時の方位を0°として500 HzのIMU各点で角速度が積算される。センサーの+Zを上と仮定し、反時計回りを正とする。内部の角度はradに統一し、J13帰還の13～16 byte（先頭を0とする）には±180°の `imu_yaw_deg` が格納される。未校正、取得エラー、100 ms超の欠測時はNaNになる。OLEDのVISIONページには受信角がYAW、推定角がESTとしてミリ度で表示される。

- 上位入力はRTT優先で、250 msの受信期限に従う。Vision有効時に指令の6～7 byteを `(符号なし値 − 32767) × π / 32767` で換算する。0xFFFFは補正に使わない。
- 通信遅延、Vision経過時間、指令受信からIMUサンプルまでの時間の合計が500 ms以内で、回転履歴が足りるときだけ補正される。観測後の回転量は補正前のジャイロ積算値から求め、1 msの端数は線形補間する。
- 最短角度差の0.1%が各点で反映される。500 msごとの判定で、回転量の絶対値の合計が1°未満かつ角度差の絶対値が10°を超えたときは全量が反映される。Visionが途切れてもジャイロ積算は続く。同期前の帰還値は起動時基準で、絶対方位の同期を示すフラグはない。
- 極座標手動操作とRTT手動操作では、駆動許可時を0°とする[ジャイロの相対方位](atlas_bringup.md#手動操作の方位維持)が使われる。Visionの再同期で操作方向は変わらない。
