# 2026-11-22 RTTの駆動継続とSW7=2での操舵初期校正

全4輪を浮かせ、SW7=2。MainのST-LINK/V3MINIE（SN `004500293033510735393935`）を用い、USB-CANはCAN1がCOM46、CAN2がCOM12。両バスをClassic CAN 1 Mbpsのlisten-onlyで採取した。

- 修正前の前進 `vx=0.040 m/s` で約7秒後に `manual=WAIT reason=FEEDBACK` を再現した。RTTは `47 Hz` の受信表示を返していた。CAN2の `0x512` 校正通知に約3秒の間隔があり、解除時点の `cal` と `range` は `3`、C610の `esc` は `F`。直前2秒間のCAN2の高速舵角 `0x232` は有効で、最大受信間隔22.5 ms。CAN2のC610帰還の最大間隔は9.8 ms。Mainは解除時に両CANへ0 Aと操舵解放を送信した。
- 修正後のRelease ELFを書き込み、照合とリセットに成功した。SHA256は `cebebab05bc4cca2ca057001fe548db81ba29da19815860be834e8e4e5d7dde0`。駆動開始前は校正通知の鮮度、全輪停止、実舵角、操舵範囲を確認する。駆動中は低優先度の校正通知の時間切れだけでは解除せず、校正有効を含意する高速実舵角とC610帰還を監視する。実舵角の無効値、帰還断、受信した校正状態の異常は従来どおり停止条件。
- SW7=2の実機でGUIの「操舵初期校正」を押すと、RTTの開始から約5.08秒で全4軸の完了を確認した。両バスに `03 03` の校正指令が出ており、校正中のC610非ゼロ電流指令は0件。SW7=0／1／2での開始、維持、完了とモード切替による停止はHALモックで確認した。
- GUIの駆動許可を100.08秒維持した。先頭の約10秒はゼロ速度指令、以降の約90秒で前進、斜め、旋回付き並進を各30秒行った。速度上限0.05 m/s、電流指令の絶対値は最大500 mA。送信設定50／100／200 Hzに対するMainの受信表示の中央値は32／62／150 Hz。CAN1／CAN2の校正通知が最大4.002／3.999秒途切れた状態でも、RTT切断と駆動許可解除は0回だった。
- GUIの「送信停止」後、両CANで0 A指令を各3フレーム確認した。終了時は全輪0 rpm、0 mA、`cal=F esc=F range=F`。

Debug／Releaseビルド、HALモック、RTT GUIのPythonテストに合格。実機のSW7=0／1での校正と接地条件での駆動は未確認。ログは `build/hardware/rtt-drive-20261122/` の `motion.jsonl`、`COM46.csv`、`COM12.csv`、`flash.txt`、`fixed-gui.jsonl`、`fixed-COM46.csv`、`fixed-COM12.csv`、`fixed-summary.json`、`fixed-final.jsonl`。
