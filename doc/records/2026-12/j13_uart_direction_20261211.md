# 2026-12-11 J13の送受信方向とRadxa ZEROでの受信確認

- LPUART1はPC0 RX、PC1 TX、1 Mbps・8N1・フロー制御なし。CubeMX設定と生成初期化を照合し、Releaseビルドと `python ./Script/test_drivers.py` が成功した。
- STM32CubeProgrammerの書き込みが停止し、ST-LinkのUSB再接続後にOpenOCDで復旧した。アプリ領域の消去状態を確認してRelease ELFを書き込み、リセット後にFlashの85,884バイトがRelease BINと全バイト一致した。使用したRelease ELFのSHA256は `BB37D0AE7561311F9162E8F20F40D47157C7AD9C0BF8EE20C8C5B97EF757669B`。起動後のLPUART1は `CR2=0x00000000`、`BRR=0x0000AA00`。
- ZEROの物理8番（GPIOAO_0）をPC0、物理10番（GPIOAO_1）をPC1へ接続した試験配線で、Linux起動後に `/dev/ttyAML0` を一時的に1 Mbpsで読み取った。31,969バイトを受信し、128バイトのfeedback 249フレームでヘッダーとCRCが一致した。計測後にコンソールの端末設定を復元し、gettyが稼働していることを確認した。
- オシロでは切り替え後にCH1からMainのfeedbackヘッダーを復号できず、CH2のトリガーは成立しなかった。Main TXはZEROでの受信により確認した。接続したままのZEROの再起動およびZEROからMainへの指令送信は未実施。

## PCからの停止指令とfeedbackの往復

- Windows PCからRadxa ZERO（`192.168.20.100`）の試験用UDPポートに停止フラグ付きmode 3を3回送信した。ZEROの既存指令ブリッジを経由し、1 MbpsのJ13でMainが受理した。Mainの128バイトfeedbackをZEROからUDPマルチキャストでPCへ返し、各フレームでCRCと指令カウンタの一致を確認した。
- 指令カウンタ92、113、136の往復はそれぞれ23.8、15.9、16.1 ms。指令は停止のみ送信した。
- 試験後に一時ブリッジを停止し、`/dev/ttyAML0` の端末設定とシリアルgettyを復元した。通常の制御サービスは停止状態。UARTを接続したままのZEROの再起動は未確認。

## STMを接続したままのZERO再起動

- STMをZEROの物理8・10番に接続し、固定IP `192.168.20.100` にSSHできる状態から `systemctl reboot` を実行した。切断後100秒以上、新しい起動のSSHを確認できず、ADBにも表示されなかったため、再起動後のPC往復は未実施。停止箇所は特定できていない。
- 代替はコンソールに指定されていない既設のUART_AO_B（`/dev/ttyAML1`）。ZERO側の物理11番をPC0、7番をPC1、9番をGNDとする。

## UART_AO_Bへ移設後の確認

- ZEROの物理7・9・11番に配線を変更して電源を入れ直した。起動IDの変更、オンボードWi-Fiの固定IP `192.168.20.100` へのSSH、UART_AO_Bオーバーレイと `/dev/ttyAML1` のピン割り当てを確認した。
- PCからカウンタ173、190、207の停止指令を送った。Mainの受信処理は216バイト進み、直近の受理済み指令番号が207になった。ZEROからPCへの独立したマルチキャスト試験では4データグラムをすべて受信した。
- UARTの戻り方向では、MainのPC1にHighとLowの遷移があり、ZERO側GPIOAO_3は約24万サンプルすべてでLowだった。 `/dev/ttyAML1` でfeedbackを受信できず、PC往復は未成立。PC1とZEROの物理7番の間は波形を照合できていない。

### 配線修正後の再試験

- 戻り配線を修正して電源を入れ直した後、固定IPへのSSHと、PCからMainへの停止指令とfeedbackの往復を確認した。指令カウンタ130、240、250がそれぞれ一致し、CRCも一致した。
- 7・9・11番ピンにSTMを接続したままSSHから `systemctl reboot` を実行した。起動IDが変わり、`192.168.20.100` へのSSHが復帰した。再起動後の `/dev/ttyAML1` で停止指令カウンタ219、180、3を送信し、PCで同じカウンタとCRCの一致を確認した。往復は順に17.5、24.1、15.9 ms。
- 試験用ブリッジを停止し、通常の制御サービスは停止状態とした。
