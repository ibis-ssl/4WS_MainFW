# 2026-12-10 J13のTX/RXスワップ検証

- 4WS Main（STM32G474）とRadxa ZEROを接続。変更前のMain Flashは手元のReleaseバイナリーと一致し、J13向けfeedbackの送信登録数は増加した。ZEROの受信は26秒間で0バイトだった。
- 4WS_MainFWのベースは `48241b7`。LPUART1のTX/RXスワップを有効にした状態で、Debug／Releaseビルドと `python ./Script/test_drivers.py` が成功した。Release ELFのSHA256は `9133D39C94B945584642F773B740F912A79AB5B6FB76E9223E34F19CF7F400C8`。
- MainのST-Linkで手動駆動とモーターデバッグが無効なことを読み取った。ZEROの制御サービスを停止した状態でReleaseの書き込みを試みたが、STM32CubeProgrammerが内部Flashの消去段階でエラーを返した。その後は同じST-Linkのデバッグインターフェースで `DEV_USB_COMM_ERR` が発生し、OpenOCDでもプローブのバージョン読み取りに失敗した。MainのUART4診断出力は継続していた。
- 変更後のFWでの書き込み照合とJ13の送受信は未確認。ZEROから機体への指令送信は行っていない。
