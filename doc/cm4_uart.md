# J13の上位UART通信

暫定の上位通信にMainのJ13を使う。Main側はLPUART1の **PC0 RX／PC1 TX、1,000,000 baud、8N1、フロー制御なし**。接続先SBCの機種・ポートは固定しない。実機結合時は両端の信号レベル、TXとRXの交差、共通GNDを確認する。デバッグ端子はUART4を使う。

`mother_4steer_v3`のJ13は1番がGND、2番がMain RX（PC0、`CM4_TX`）、3番がMain TX（PC1、`CM4_RX`）。Radxa ZEROのUART_AO_Bを使う場合、J13の1・2・3番をそれぞれZEROの物理ピン9・11・7に接続する。

| 方向 | フレーム | 実装 |
|---|---|---|
| SBC → Main | [Orion互換72 byte指令](../specs/common/control_packet.md#cm4main-パケット72-バイト) | `0xFE`で同期し、byte 0～70の加算チェックサムを検証。64 byte本体を既存の`UPPER_CM4`入力へ渡す。種別3・5は既存の上位入力判定に従う。`FWVR`／`FWUP`は処理対象外 |
| Main → SBC | [共通128 byteフィードバック](../specs/common/feedback_packet.md)＋[駆動状態通知](../specs/common/drive_status.md) | `AB EB`（4WS）、CRC-8/ATM、最後に受理したJ13指令の`check_counter`、TX登録数を格納。両フレームをまとめて136 byteのDMA送信とし、メインループから8 ms間隔を目標に送信。DMA送信中または周辺基板のFW更新中はその回を見送る |

RXはDMA1 Channel3の512 byte循環バッファ、TXはChannel4の専用バッファを使う。LPUART1と両DMA IRQはBoard側が管理する。受信欠落・UARTエラー後は途中のフレームを破棄する。フレーム検証・入力の公開・フィードバックの生成はメインループで行う。

現行フィードバックには、取得済みの電源電圧・温度・Fault、ボール検知、マウス品質、C610ローター回転数と操舵角・温度を格納する。未取得・期限切れの一部の浮動小数点値と未実装の位置・姿勢・オドメトリにはNaN、無効な操舵角には`0xFFFF`を使う。未実装の整数値は0で送る。マウスの変位はセンサー軸の積算値のため、共通帰還の位置・速度には流用しない。

入力元の優先順位は既存のRTT優先と250 msの鮮度判定を使う。RTTの失効後は新たなUART指令から上位入力を選ぶ。[操舵初期校正](../specs/common/control_packet.md#atlasの操舵初期校正)はUART入力の立ち上がりを監視し、RTTの初期校正と同じ開始条件を使う。継続と中止は[停止判定](../specs/common/safety_stop.md#atlasの操舵初期校正)に従う。SW7=0～2の[極座標手動操作](atlas_bringup.md#j13で極座標手動操作)は専用フラグ付きMode 3を使う。通常AI指令からの走行、Mode 5による駆動とUART経由のFW更新は未実装。[実装・検証計画](implementation_plan.md)
