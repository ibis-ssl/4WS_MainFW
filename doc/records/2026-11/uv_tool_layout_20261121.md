# PCツールの配置とuv起動

2026-11-21。ステア基板FWの分類に合わせ、MainのGUI・診断・解析・OpenOCD設定を `Tool/` に移した。FWのビルド・書き込み・更新・開発検証の入口は `Script/` に置く。[開発基準](../../development.md#pcツールの開発基準)

- `uv sync --locked --extra can-capture` 後に公開7コマンドの `--help` と、Tk・CANRush・SWD読取りモジュールの読み込みを確認した。標準構成の `uv sync --locked` 後もRTT GUIのヘルプとCAN帯域試算が動作した。
- `uv run --locked python -m unittest discover -s Tests -p test_main_rtt_gui.py` と `uv run --locked ./Script/test_drivers.py` が成功。
- 実機への接続・書き込みと駆動試験は未実施。

## RTT GUIのST-Link自動接続

- `uv run --locked python -m unittest discover -s Tests -p test_main_rtt_gui.py -v` で列挙結果の解析と、0台・1台・複数台の選択処理を確認した。複数台ケースはモックで確認した。
- 実機のSTLINK-V3MINIE 1台を列挙し、GUI起動からMainの `INPUT sw=3` を受信するまでの自動接続を2回確認した。終了後にGUIのOpenOCDプロセスが残っていないことを照合した。書き込み・リセット・駆動操作は行っていない。
