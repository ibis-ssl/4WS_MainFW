# SW7別OLED・FW識別情報・上位入力

2026-11-21。4WS Mainの `6d43747` に対する差分。STM32G474向けビルドとHALモックで検証した。

- `./Script/build.ps1 -Configuration Debug -Rebuild` と `./Script/build.ps1 -Configuration Release -Rebuild` が成功。Debug ELFのSHA256は `133b71f5521baa0ef0a1a85a146a0d65077e4f754b13e1af4f4d64052ae48f13`、Releaseは `b9657733e2dc523c8f53758b259fc3698e7b70eac5ad05f75668936836c308b5`。
- `build/sw7-oled-clean/Debug` と `build/sw7-oled-clean/Release` の空ディレクトリーでもCMake構成からELF・bin・hex生成まで成功。
- `python ./Script/test_drivers.py` が成功。RTTのフレーム検証、CM4入力APIとの競合でのRTT優先、期限切れと新着CM4への切替、受信統計を確認した。
- モックのSW7・ADC、FDCAN受信、SH1106のI2C転送を通し、概要での入力元表示、FWページの読取り要求と表示、モード8でページ送りせず初期角を表示することを確認した。電源FW照会はCAN2 `0x611`、ステアは基板ID照合済みの保守offsetを使用。
- キッカー試験の左ボタンで充電停止を送ること、電源リセット要求をモード9に入ってボタンを解放した後だけ送ることを確認した。
- このFWでの実機書込み、画面表示、CAN応答、アクチュエーター試験は未実施。CM4物理SPIと上位コマンドによる出力は未実装。

## 上位ページの見出し変更

`0～2` の先頭行にページ番号とタイトルをまとめた。`python ./Script/test_drivers.py` で先頭行 `01/18 UPPER`、最下段の空欄、続くRTT入力表示を確認した。Debug／Releaseのビルドも成功。実機表示は未確認。
