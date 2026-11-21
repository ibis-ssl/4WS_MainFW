# Main RTT GUIとボタン入力

2026-11-21。MainのSW7別操作にRTTボタン入力を追加し、PCのTk GUIで上位指令とボタンを操作できるようにした。[操作手順](../../atlas_bringup.md#rtt-gui)

- Debug／Releaseの `./Script/build.ps1 -Configuration <構成>` が成功。
- `python ./Script/test_drivers.py` が成功。RTTボタンのSW7不一致・複数押下の拒否、初回ニュートラル、解放・更新途絶・物理操作への切替による停止、および上位指令の5 m/s境界を確認した。
- `python -m unittest discover -s Tests -p test_main_rtt_gui.py -v` が成功。64 byteの符号化と、ループバックTCPでの連続送信中の指令・レート変更、ボタン押下・解除を検証した。TkのGUIを模擬Mainへ接続し、操作と応答の反映を確認した。
- 実機書き込み・実駆動・ST-Link経由の実受信レートは未確認。上位指令は現行Mainの診断入力に接続する。
