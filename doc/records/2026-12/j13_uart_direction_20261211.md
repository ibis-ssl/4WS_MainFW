# 2026-12-11 J13の送受信方向とRadxa ZEROでの受信確認

- LPUART1はPC0 RX、PC1 TX、1 Mbps・8N1・フロー制御なし。CubeMX設定と生成初期化を照合し、Releaseビルドと `python ./Script/test_drivers.py` が成功した。
- STM32CubeProgrammerの書き込みが停止し、ST-LinkのUSB再接続後にOpenOCDで復旧した。アプリ領域の消去状態を確認してRelease ELFを書き込み、リセット後にFlashの85,884バイトがRelease BINと全バイト一致した。使用したRelease ELFのSHA256は `BB37D0AE7561311F9162E8F20F40D47157C7AD9C0BF8EE20C8C5B97EF757669B`。起動後のLPUART1は `CR2=0x00000000`、`BRR=0x0000AA00`。
- ZEROの物理8番（GPIOAO_0）をPC0、物理10番（GPIOAO_1）をPC1へ接続した試験配線で、Linux起動後に `/dev/ttyAML0` を一時的に1 Mbpsで読み取った。31,969バイトを受信し、128バイトのfeedback 249フレームでヘッダーとCRCが一致した。計測後にコンソールの端末設定を復元し、gettyが稼働していることを確認した。
- オシロでは切り替え後にCH1からMainのfeedbackヘッダーを復号できず、CH2のトリガーは成立しなかった。Main TXはZEROでの受信により確認した。接続したままのZEROの再起動およびZEROからMainへの指令送信は未実施。
