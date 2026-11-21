# 開発スクリプト

FWのビルド・書き込み・更新と開発検証の実行入口を置く。GUI・診断・解析は [Tool](../Tool/README.md) を参照する。コマンドはプロジェクトルートのWindows PowerShellで実行する。

| ファイル | 用途と主な引数 |
|---|---|
| `build.ps1` | `-Configuration Debug`／`Release`。全成果物の再ビルドは `-Rebuild` |
| `flash.ps1` | 既存ELFの書き込み。 `-List` はプローブ列挙、`-ConnectOnly` は接続確認、`-DryRun` は実行コマンド表示 |
| `build_and_flash.ps1` | ビルド後に書き込み。 `-DryRun` でもビルドを実行する |
| `uv run ./Script/test_drivers.py` | HALモックを使ったホスト検証。ホストCコンパイラーを指定する場合は `--cc` |
| `uv run main-debug-rtt` | RTTでステア温度、ステア更新、電源FWの照会・更新を実行する。[温度とステアFW更新](../doc/steer_fw_update.md)・[電源FW操作](../doc/power_bringup.md#電源fw照会更新) |
| `common.ps1` | PowerShellスクリプト共通のツール探索・実行処理 |

書き込みと再生成は[開発手順](../doc/development.md)、CAN採取と読取りの使い分けは[結合手順](../doc/atlas_bringup.md)を参照する。
