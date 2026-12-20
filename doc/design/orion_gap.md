# OrionとAtlasの機能差

2026-12-20にOrion Main `0dbb145`、Atlas Main `3301566`、SBCのOrion_CM4 `2cd733e` とAtlasが参照する共通仕様を照合した。対象は通常運転、操作モード、保守、診断の実行経路。実機の搭載状態と動作は確認していない。Orionのファイル名は `G474_Orion_main/Core/Src/` からの相対パスで示す。

比較後、下表の診断6件、[温度Fault](../drivers.md#モーターの温度異常)、[J13通信断時の自動再起動](../cm4_uart.md#通信断と自動再起動)を実装した。過電流時の自動復帰は採用しない。以下は比較時点の差分を示す。

## 現行の機器と通信仕様で追加できる機能

ここでは出力許可、停止条件、通信形式を変更せずに追加できる範囲に限定した。旧機種の割り込み処理や定数には依存しない。

| 機能とOrionの参照先 | Atlasで利用できるもの | 追加内容と確認方法 |
|---|---|---|
| J13指令の更新停止検出。ai_comm.c の checkConnect2AI、main.c の Dt | [上位入力](../../Application/App/app_upper_input.c)に受理時刻・Hz・拒否数があり、極座標では重複・逆順も拒否される | 正常フレームの最終受信、指令の最終受理、check_counterの最終変化を別々に表示する。固定番号の連送、200→0、完全途絶、保守フレームで確認する。AI側停止の断定にはSBCの採番条件も必要になる |
| UARTの受信障害の内訳。main.c、ai_comm.c | [J13ドライバ](../../Application/Board/board_cm4_uart.c)にはDMAの欠落検出と再開処理がある | チェックサム不一致、UARTのPE・FE・NE・ORE、DMA上書き、再開失敗を別集計する。破損フレーム挿入後の再同期と二重計上の有無を確認する |
| 走行エンコーダーの整合性。odom.c の omniOdometryUpdate | [C610の受信処理](../../Application/App/app_motor_debug.c)にローター角、rpm、受信時刻、積算の連続性判定がある | 角度差とrpmから予測した回転量の差を輪別に平均・最大で表示する。連続性のある区間だけを使い、折返し、逆転、欠落を試す。CANの遅れも含むため、センサー故障の断定には使わない |
| CAN指令の登録時刻差。can_ibis.c の can_tx_debug | [CAN統計](../../Application/Board/board_can.h)と両バスの0x200送信経路がある | 同一周期でのCAN1・2の登録時刻差、最大値、片側失敗数を記録する。物理送信の時刻差は別途CAN採取で照合する |
| 処理区間ごとの所要時間。main.c の tim_cnt_now と tim_cnt_max | TIM6の全体時間・進入遅延、OLED転送、制御の欠落周期は測定済みの項目 | [メインループ](../../Application/App/app.c)のCAN回収、制御計算、J13、表示の直近・最大時間を計測する。計測の有無で周期超過と受信破棄を比較する |
| Fault名と直近異常の表示。error.c、main.c | [OLED](../../Application/App/app_oled_pages.c)に直近4件の発信元・コード・値と現在のFaultがあり、周辺起動の失敗段階も表示される | Atlasで発信元と意味が確定したコードだけに名称を付ける。未知値はバス・数値を残す。エラー解除や自動再試行は別に判断する |


着手順はJ13の受信・番号変化、CAN登録時刻差と処理時間、輪別の整合性を推奨する。順に、上位入力の途絶、Mainの処理遅延、個別機器の帰還異常を切り分けられる。RAMの追加を抑えるため統計は件数・累計・最大値を中心とし、長時間の履歴はPC側に残す。

## 実装前に方針を決める機能

| 機能とOrionの参照先 | Atlasの現状と必要な判断 |
|---|---|
| Main単体の250 Hz走行CSV。state_func.c の captureDriveLog、main.c の DRIVE_LOG | AtlasはRTTベンチログと[制御診断](../../specs/common/drive_status.md)に加え、Orion_CM4のPCツールに約125 Hzのfeedback.csv、commands.csvとTracker比較がある。制御周期ごとの取得が必要なら、4WSの列、UART4の帯域、間引き、欠落表示を決める |
| 通常AI走行と指令確認モード。state_func.c の maintaskRun、robot_control.c | SW7の0～2でJ13の極座標手動走行が可能。Orionのモード2は走行出力を抑止する。通常AI指令の許可形式、Vision喪失時の停止、手動との優先順位、モード2の出力範囲を決める。SBCの forward_ai_cmd_v2.cpp でもAtlasでは終端速度付き位置目標が除外される |
| 上位からの充電・キック・ドリブル。can_ibis.c の sendActuatorCanCmdRun | [試験操作](../power_bringup.md)と指令の読取りは実装済み。実戦出力は未接続。対象基板、駆動方式、充電許可、センサーの採用元、再発射条件、途絶時の停止を決める。Orionの試験設定とAtlasの制限値は異なる |
| ローカルカメラの横移動補助。ai_comm.c、state_func.c | OrionはUARTの64～70を読み、手動時に検出位置で横速度を補正する。現行の[共通指令](../../specs/common/control_packet.md)では同領域は未定義でSBCがゼロを送る。カメラ搭載、SBCでの補正か別経路か、座標・期限・操作権を決める |
| 駆動モーターの温度・電流と高温時の加速抑制。state_func.c の motorHighTemp、ai_comm.c | Orionは駆動温度60℃超で加速増強を省く。Atlasはステア温度と電源温度を取得するが、駆動温度は未取得。C610の電流生値とJ13の電流指令は別。温度の測定点、電流換算、欠測時の扱い、制限値を決める |
| SW7の7・8。state_func.c の latencyCheck、motorCalibration | [7・8は表示専用](local_modes_oled.md)。7の旋回試験には許可・上限・停止条件が必要。8の旧BLDCキャリブレーションは4WSのステア初期化キャリブレーションと別で、ステアキャリブレーションは既に3とJ13にある。8に操作を追加する目的を決める |
| 通信断での自動再起動。ai_comm.c の commStateCheck | OrionはAI接続実績がありモード2以外でCM4切断が続くと自己リセットする。コメントの3秒と異なり条件は500 Hzで3000回超。AtlasはUART再開と指令失効を実装済み。Main再起動時は周辺も再起動するため、再起動可否と復帰条件を決める |
| 過電流からの自動復帰とCAN異常の再通知。stop_state_control.c、can_ibis.c | Orionには特定BLDC過電流で最大10回の解除と3秒の停止があり、エラーモード中は両バスへ0x000を繰り返し送る。AtlasはFaultを保持し、電源Fault時の通知は各バスで送信登録成功まで。対象コード、復帰操作、通知周期と他基板の反応を決める |
| 共通帰還の不足欄。ai_comm.c の sendRobotInfo | [Atlas帰還](../../specs/common/feedback_packet.md)の7～8、18～19、28はゼロ固定。Orionは7～8にエラー補足、18に第2ボール値、28にキック状態を入れる。Atlasでも0x240の2値はOLEDで確認できる。無線に載せる前に発信元、状態定義、受信側との互換性を決める |
| 旧FWVR一括照会。main.c の fw_version_start | [Atlas更新](../atlas_update.md)ではFWUPとATJ13、OLEDやRTTで個別照会できる。旧FWVRは通常入力から除外される。PC側で既存の照会結果を一覧化するだけなら可能。両スロットと周辺の旧応答を再現するには機器対応、識別値、応答形式を決める |

## 未実装として数えない項目

- Orionの位置・速度推定の一部は、AtlasではMainの輪別積算とSBCの `cm4/bridge/atlas_odometry.h` に分担される。[J13の仕様](../cm4_uart.md)でNaNとなる欄だけを見て未実装と判断しない。
- Orionのオムニ角制御は4WSの操舵配分とC610制御に置き換わっている。旧モーターのゲインやCAN指令は移植対象に含めない。
- 起動音、警報、LED、手動試験、マウス、Visionによる方位補正、FW更新にはAtlas側の実装がある。Orionの未呼出し関数やコメントアウトされた処理は稼働機能に数えていない。
